#include "cdlod_terrain.hpp"
#include "airfield_vegetation.hpp"
#include "../third_party/stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nsim {

namespace {

inline float hash2_tile(int ix, int iy, int period, uint32_t seed) {
    int x = ((ix % period) + period) % period;
    int y = ((iy % period) + period) % period;
    uint32_t h = static_cast<uint32_t>(x) * 374761393u ^ static_cast<uint32_t>(y) * 668265263u ^ seed;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return static_cast<float>(h & 0xFFFFu) * (1.0f / 65535.0f);
}

inline uint32_t hash3_tile(int x, int y, int z, int period, uint32_t seed) {
    auto wrap = [period](int v) { return ((v % period) + period) % period; };
    uint32_t h = static_cast<uint32_t>(wrap(x)) * 0x8da6b343u ^
                 static_cast<uint32_t>(wrap(y)) * 0xd8163841u ^
                 static_cast<uint32_t>(wrap(z)) * 0xcb1ab31fu ^ seed;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h;
}

inline float worley3_tile(float x, float y, float z, int cells, uint32_t seed) {
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    const int iz = static_cast<int>(std::floor(z));
    float min_d2 = 4.0f;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int cx = ix + dx, cy = iy + dy, cz = iz + dz;
                const uint32_t h0 = hash3_tile(cx, cy, cz, cells, seed);
                const uint32_t h1 = hash3_tile(cx, cy, cz, cells, seed ^ 0x9e3779b9u);
                const float px = static_cast<float>(cx) + (h0 & 0xFFFFu) * (1.0f / 65536.0f) - x;
                const float py = static_cast<float>(cy) + (h0 >> 16) * (1.0f / 65536.0f) - y;
                const float pz = static_cast<float>(cz) + (h1 & 0xFFFFu) * (1.0f / 65536.0f) - z;
                min_d2 = std::min(min_d2, px * px + py * py + pz * pz);
            }
        }
    }
    return 1.0f - std::clamp(std::sqrt(min_d2) * 0.77f, 0.0f, 1.0f);
}

inline float vnoise_tile(float u, float v, int period, uint32_t seed) {
    float x = u * period, y = v * period;
    int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    float fx = x - ix, fy = y - iy;
    float ux = fx * fx * (3.0f - 2.0f * fx), uy = fy * fy * (3.0f - 2.0f * fy);
    float a = hash2_tile(ix, iy, period, seed) * (1.0f - ux) + hash2_tile(ix + 1, iy, period, seed) * ux;
    float b = hash2_tile(ix, iy + 1, period, seed) * (1.0f - ux) + hash2_tile(ix + 1, iy + 1, period, seed) * ux;
    return a * (1.0f - uy) + b * uy;
}

inline float fbm_tile(float u, float v, int p, int oct, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    for (int o = 0; o < oct; o++) {
        sum += amp * vnoise_tile(u, v, p, seed + static_cast<uint32_t>(o) * 1013u);
        norm += amp; amp *= 0.5f; p *= 2;
    }
    return sum / norm;
}

inline float worley_tile(float u, float v, int cells, uint32_t seed) {
    float x = u * cells, y = v * cells;
    int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    float min_d2 = 9.0f;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int cx = ix + dx, cy = iy + dy;
            float px = cx + hash2_tile(cx, cy, cells, seed + 17u) - x;
            float py = cy + hash2_tile(cx, cy, cells, seed + 97u) - y;
            min_d2 = std::min(min_d2, px * px + py * py);
        }
    }
    return 1.0f - std::clamp(std::sqrt(min_d2), 0.0f, 1.0f);
}

} // namespace

CdlodTerrain::~CdlodTerrain() {
    shutdown();
}

GLuint CdlodTerrain::load_tex2d(const std::string &path, bool srgb, bool mipmaps, bool repeat) {
    int w = 0, h = 0, ch = 0;
    unsigned char *pix = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!pix || w <= 0 || h <= 0) {
        std::fprintf(stderr, "[TERRAIN] Failed to load texture: %s\n", path.c_str());
        if (pix) stbi_image_free(pix);
        return 0;
    }
    int levels = 1;
    if (mipmaps) {
        int m = std::max(w, h);
        while (m > 1) { m >>= 1; levels++; }
    }
    GLuint tex = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &tex);
    glTextureStorage2D(tex, levels, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, w, h);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(tex, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    if (mipmaps) glGenerateTextureMipmap(tex);
    glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, mipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_T, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    if (mipmaps) glTextureParameterf(tex, GL_TEXTURE_MAX_ANISOTROPY, 4.0f);
    stbi_image_free(pix);
    return tex;
}

static GLuint load_rock_normal_and_arm(const std::string &normal_path, const std::string &arm_path) {
    int nw = 0, nh = 0, nch = 0;
    unsigned char *npix = stbi_load(normal_path.c_str(), &nw, &nh, &nch, 4);
    if (!npix || nw <= 0 || nh <= 0) {
        std::fprintf(stderr, "[TERRAIN] Failed to load rock normal: %s\n", normal_path.c_str());
        if (npix) stbi_image_free(npix);
        return 0;
    }
    int aw = 0, ah = 0, ach = 0;
    unsigned char *apix = stbi_load(arm_path.c_str(), &aw, &ah, &ach, 4);
    const bool have_arm = (apix && aw == nw && ah == nh);
    if (!have_arm && apix) {
        std::fprintf(stderr, "[TERRAIN] Rock ARM size mismatch (%dx%d vs %dx%d), using default\n", aw, ah, nw, nh);
    }
    const size_t npixels = static_cast<size_t>(nw) * nh;
    for (size_t i = 0; i < npixels; ++i) {
        npix[i * 4 + 2] = have_arm ? apix[i * 4 + 0] : 232; // B = crevice AO from rock_arm.jpg R
        npix[i * 4 + 3] = have_arm ? apix[i * 4 + 1] : 208; // A = micro-roughness from rock_arm.jpg G
    }
    if (apix) stbi_image_free(apix);

    int levels = 1;
    for (int m = std::max(nw, nh); m > 1; m >>= 1) levels++;
    GLuint tex = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &tex);
    glTextureStorage2D(tex, levels, GL_RGBA8, nw, nh);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage2D(tex, 0, 0, 0, nw, nh, GL_RGBA, GL_UNSIGNED_BYTE, npix);
    glGenerateTextureMipmap(tex);
    glTextureParameteri(tex, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(tex, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureParameterf(tex, GL_TEXTURE_MAX_ANISOTROPY, 4.0f);
    stbi_image_free(npix);
    return tex;
}

bool CdlodTerrain::load_sat_array_16(const std::string &atlas_path) {
    int w = 0, h = 0, ch = 0;
    unsigned char *pix = stbi_load(atlas_path.c_str(), &w, &h, &ch, 4);
    if (!pix || w < 256 || h < 256) {
        std::fprintf(stderr, "[TERRAIN] Failed to load 16-pattern atlas: %s\n", atlas_path.c_str());
        if (pix) stbi_image_free(pix);
        return false;
    }
    int sw = w / 4, sh = h / 4;
    int levels = 1;
    for (int m = std::max(sw, sh); m > 1; m >>= 1) levels++;

    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &sat_array_tex_);
    glTextureStorage3D(sat_array_tex_, levels, GL_RGBA8, sw, sh, 16);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    std::vector<uint8_t> tile(static_cast<size_t>(sw) * sh * 4);
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 4; col++) {
            int layer = row * 4 + col;
            for (int y = 0; y < sh; y++) {
                const uint8_t *src = pix + (static_cast<size_t>(row * sh + y) * w + col * sw) * 4;
                std::memcpy(tile.data() + static_cast<size_t>(y) * sw * 4, src, static_cast<size_t>(sw) * 4);
            }
            glTextureSubImage3D(sat_array_tex_, 0, 0, 0, layer, sw, sh, 1, GL_RGBA, GL_UNSIGNED_BYTE, tile.data());
        }
    }
    // Native hardware mipmaps + seamless GL_REPEAT across all 16 regional patterns (ZERO manual fract() seams!)
    glGenerateTextureMipmap(sat_array_tex_);
    glTextureParameteri(sat_array_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(sat_array_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(sat_array_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(sat_array_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureParameterf(sat_array_tex_, GL_TEXTURE_MAX_ANISOTROPY, 4.0f);
    stbi_image_free(pix);
    return true;
}

bool CdlodTerrain::load_cloud_vol_3d(const std::string &atlas_path) {
    int w = 0, h = 0, ch = 0;
    unsigned char *pix = stbi_load(atlas_path.c_str(), &w, &h, &ch, 4);
    if (!pix || w < 64 || h < 64) {
        std::fprintf(stderr, "[TERRAIN] Failed to load 3D cloud volume: %s\n", atlas_path.c_str());
        if (pix) stbi_image_free(pix);
        return false;
    }
    // Upsample the 4x4 16-slice atlas smoothly via cyclic Catmull-Rom in Z into a true
    // isotropic 64x64x64 mipmapped 3D Perlin-Worley volume (eliminates 16-slice horizontal Z-kinks!).
    const int sw = w / 4, sh = h / 4;
    auto sample_atlas = [&](int z_slice, float u, float v, int comp) -> float {
        const int sz = ((z_slice % 16) + 16) % 16;
        const int row = sz / 4, col = sz % 4;
        const float fx = u * sw - 0.5f, fy = v * sh - 0.5f;
        const int ix0 = static_cast<int>(std::floor(fx)), iy0 = static_cast<int>(std::floor(fy));
        const float tx = fx - ix0, ty = fy - iy0;
        auto px = [&](int dx, int dy) -> float {
            const int x = ((ix0 + dx) % sw + sw) % sw;
            const int y = ((iy0 + dy) % sh + sh) % sh;
            return pix[(static_cast<size_t>(row * sh + y) * w + (col * sw + x)) * 4 + comp] * (1.0f / 255.0f);
        };
        return std::lerp(std::lerp(px(0, 0), px(1, 0), tx), std::lerp(px(0, 1), px(1, 1), tx), ty);
    };
    auto vnoise3 = [&](float x, float y, float z, int cells, uint32_t seed) -> float {
        const float sx = x * cells, sy = y * cells, sz = z * cells;
        const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy)), iz = static_cast<int>(std::floor(sz));
        const float fx = sx - ix, fy = sy - iy, fz = sz - iz;
        const float ux = fx * fx * (3.0f - 2.0f * fx);
        const float uy = fy * fy * (3.0f - 2.0f * fy);
        const float uz = fz * fz * (3.0f - 2.0f * fz);
        auto hval = [&](int dx, int dy, int dz) {
            return (hash3_tile(ix + dx, iy + dy, iz + dz, cells, seed) & 0xFFFFu) * (1.0f / 65535.0f);
        };
        const float x00 = std::lerp(hval(0, 0, 0), hval(1, 0, 0), ux);
        const float x10 = std::lerp(hval(0, 1, 0), hval(1, 1, 0), ux);
        const float x01 = std::lerp(hval(0, 0, 1), hval(1, 0, 1), ux);
        const float x11 = std::lerp(hval(0, 1, 1), hval(1, 1, 1), ux);
        return std::lerp(std::lerp(x00, x10, uy), std::lerp(x01, x11, uy), uz);
    };

    constexpr int VD = 64;
    std::vector<uint8_t> vol(static_cast<size_t>(VD) * VD * VD * 4);
    for (int z = 0; z < VD; ++z) {
        const float fz = (z + 0.5f) / VD;
        const float zpos = fz * 16.0f;
        const int z1 = static_cast<int>(std::floor(zpos));
        const float tz = zpos - z1;
        const float tz2 = tz * tz, tz3 = tz2 * tz;
        const float w0 = -0.5f * tz + tz2 - 0.5f * tz3;
        const float w1 = 1.0f - 2.5f * tz2 + 1.5f * tz3;
        const float w2 = 0.5f * tz + 2.0f * tz2 - 1.5f * tz3;
        const float w3 = -0.5f * tz2 + 0.5f * tz3;
        for (int y = 0; y < VD; ++y) {
            const float fy = (y + 0.5f) / VD;
            for (int x = 0; x < VD; ++x) {
                const float fx = (x + 0.5f) / VD;
                const size_t idx = ((static_cast<size_t>(z) * VD + y) * VD + x) * 4;
                const float fbm_lo = vnoise3(fx, fy, fz, 3, 0x41a729u) * 0.62f + vnoise3(fx, fy, fz, 6, 0x9b3185u) * 0.38f;
                const float fbm_hi = vnoise3(fx, fy, fz, 5, 0xc7041fu) * 0.58f + vnoise3(fx, fy, fz, 10, 0x2f8e6du) * 0.42f;
                for (int c = 0; c < 4; ++c) {
                    const float cat = w0 * sample_atlas(z1 - 1, fx, fy, c) + w1 * sample_atlas(z1, fx, fy, c)
                                    + w2 * sample_atlas(z1 + 1, fx, fy, c) + w3 * sample_atlas(z1 + 2, fx, fy, c);
                    float val = (c == 0) ? std::lerp(cat, fbm_lo, 0.38f)
                              : (c == 1) ? std::lerp(cat, fbm_hi, 0.35f)
                              : (c == 3) ? fbm_lo : cat;
                    vol[idx + c] = static_cast<uint8_t>(std::clamp(val, 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }
    }
    glCreateTextures(GL_TEXTURE_3D, 1, &cloud_vol_tex_);
    glTextureStorage3D(cloud_vol_tex_, 7, GL_RGBA8, VD, VD, VD);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTextureSubImage3D(cloud_vol_tex_, 0, 0, 0, 0, VD, VD, VD, GL_RGBA, GL_UNSIGNED_BYTE, vol.data());
    glGenerateTextureMipmap(cloud_vol_tex_);
    glTextureParameteri(cloud_vol_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(cloud_vol_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(cloud_vol_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(cloud_vol_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureParameteri(cloud_vol_tex_, GL_TEXTURE_WRAP_R, GL_REPEAT);
    stbi_image_free(pix);
    return true;
}

void CdlodTerrain::build_procedural_cloud_and_micro_tex() {
    // 1. 256x256 seamless Perlin-Worley macro cloud coverage map (shared by volumetric clouds & terrain cloud shadows!)
    constexpr int CN = 256;
    std::vector<uint8_t> crgba(CN * CN * 4);
    for (int y = 0; y < CN; y++) {
        float v = static_cast<float>(y) / CN;
        for (int x = 0; x < CN; x++) {
            float u = static_cast<float>(x) / CN;
            float perlin = fbm_tile(u, v, 4, 4, 808u);
            float w1 = worley_tile(u, v, 6, 909u);
            float w2 = worley_tile(u, v, 14, 1010u);
            float w3 = worley_tile(u, v, 28, 1111u);
            float base_s = std::clamp(perlin * 0.58f + w1 * 0.30f + w2 * 0.12f, 0.0f, 1.0f);
            float ero = std::clamp(w2 * 0.62f + w3 * 0.38f, 0.0f, 1.0f);
            float mac = fbm_tile(u, v, 2, 3, 1212u);
            size_t di = (static_cast<size_t>(y) * CN + x) * 4;
            crgba[di + 0] = static_cast<uint8_t>(base_s * 255.0f);
            crgba[di + 1] = static_cast<uint8_t>(ero * 255.0f);
            crgba[di + 2] = static_cast<uint8_t>(mac * 255.0f);
            crgba[di + 3] = 255;
        }
    }
    glCreateTextures(GL_TEXTURE_2D, 1, &cloud_noise_tex_);
    glTextureStorage2D(cloud_noise_tex_, 6, GL_RGBA8, CN, CN);
    glTextureSubImage2D(cloud_noise_tex_, 0, 0, 0, CN, CN, GL_RGBA, GL_UNSIGNED_BYTE, crgba.data());
    glGenerateTextureMipmap(cloud_noise_tex_);
    glTextureParameteri(cloud_noise_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(cloud_noise_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(cloud_noise_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(cloud_noise_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);

    // Prebaked tileable 3D Worley erosion detail. The shader maps the 64-texel
    // tile to 64 m, with two texels per smallest cellular feature near the aircraft. Mips filter away
    // detail as it falls below a pixel, so the weather pass adds no CPU work.
    constexpr int DN = 64;
    std::vector<uint8_t> cloud_detail(static_cast<size_t>(DN) * DN * DN * 4);
    for (int z = 0; z < DN; ++z) {
        for (int y = 0; y < DN; ++y) {
            for (int x = 0; x < DN; ++x) {
                const size_t i = ((static_cast<size_t>(z) * DN + y) * DN + x) * 4;
                const float fx = (x + 0.5f) / DN, fy = (y + 0.5f) / DN, fz = (z + 0.5f) / DN;
                cloud_detail[i + 0] = static_cast<uint8_t>(worley3_tile(fx * 14.0f, fy * 14.0f, fz * 14.0f, 14, 0x3812a5u) * 255.0f + 0.5f);
                cloud_detail[i + 1] = static_cast<uint8_t>(worley3_tile(fx * 7.0f, fy * 7.0f, fz * 7.0f, 7, 0x95c317u) * 255.0f + 0.5f);
                cloud_detail[i + 2] = static_cast<uint8_t>(worley3_tile(fx * 4.0f, fy * 4.0f, fz * 4.0f, 4, 0x6a09e6u) * 255.0f + 0.5f);
                cloud_detail[i + 3] = static_cast<uint8_t>(worley3_tile(fx * 2.0f, fy * 2.0f, fz * 2.0f, 2, 0xbb67aeu) * 255.0f + 0.5f);
            }
        }
    }
    glCreateTextures(GL_TEXTURE_3D, 1, &cloud_detail_tex_);
    glTextureStorage3D(cloud_detail_tex_, 7, GL_RGBA8, DN, DN, DN);
    glTextureSubImage3D(cloud_detail_tex_, 0, 0, 0, 0, DN, DN, DN, GL_RGBA, GL_UNSIGNED_BYTE, cloud_detail.data());
    glGenerateTextureMipmap(cloud_detail_tex_);
    glTextureParameteri(cloud_detail_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(cloud_detail_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(cloud_detail_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(cloud_detail_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTextureParameteri(cloud_detail_tex_, GL_TEXTURE_WRAP_R, GL_REPEAT);

    // 2. 512x512 RGBA8 high-detail micro-detail map: R=grass blades, G=sand/pebbles, B=clustered Iberian bushes, A=road grit
    constexpr int MN = 512;
    std::vector<uint8_t> mrgba(MN * MN * 4);
    for (int y = 0; y < MN; y++) {
        float v = static_cast<float>(y) / MN;
        for (int x = 0; x < MN; x++) {
            float u = static_cast<float>(x) / MN;
            float grass = std::clamp(fbm_tile(u, v, 14, 3, 6101u) * 0.45f + worley_tile(u, v, 32, 6102u) * 0.35f + hash2_tile(x, y, MN, 6105u) * 0.20f, 0.0f, 1.0f);
            float sand  = std::clamp(worley_tile(u, v, 48, 6201u) * 0.45f + vnoise_tile(u, v, 128, 6203u) * 0.35f + hash2_tile(x, y, MN, 6204u) * 0.20f, 0.0f, 1.0f);
            float bush_raw = worley_tile(u, v, 18, 6302u) * (0.68f + 0.32f * fbm_tile(u, v, 8, 3, 6301u)) + (vnoise_tile(u, v, 96, 6303u) - 0.5f) * 0.22f;
            float bush  = std::clamp((bush_raw - 0.28f) * 1.65f, 0.0f, 1.0f);
            // Store leaf transmission alongside crown relief in the same atlas.
            float leaf = vnoise_tile(u, v, 128, 6401u);
            float transmission = bush * (0.50f + 0.50f * leaf);
            size_t di = (static_cast<size_t>(y) * MN + x) * 4;
            mrgba[di + 0] = static_cast<uint8_t>(grass * 255.0f);
            mrgba[di + 1] = static_cast<uint8_t>(sand  * 255.0f);
            mrgba[di + 2] = static_cast<uint8_t>(bush  * 255.0f);
            mrgba[di + 3] = static_cast<uint8_t>(transmission * 255.0f);
        }
    }
    glCreateTextures(GL_TEXTURE_2D, 1, &micro_detail_tex_);
    glTextureStorage2D(micro_detail_tex_, 7, GL_RGBA8, MN, MN);
    glTextureSubImage2D(micro_detail_tex_, 0, 0, 0, MN, MN, GL_RGBA, GL_UNSIGNED_BYTE, mrgba.data());
    glGenerateTextureMipmap(micro_detail_tex_);
    glTextureParameteri(micro_detail_tex_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(micro_detail_tex_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(micro_detail_tex_, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(micro_detail_tex_, GL_TEXTURE_WRAP_T, GL_REPEAT);

    // 3. 6-layer climate-specific canopy relief+normal+leaf-porosity array (256x256 RGBA8 = 2.0 MB VRAM across F1..F3):
    //    0=Atlantic Broadleaf, 1=Montane Scots/Fir Spires, 2=Subalpine Open Pine,
    //    3=Mediterranean Stone Pine Umbrella, 4=Warm Dry Maquis/Garrigue, 5=Riparian Poplar/Willow.
    if (max_tex_units_ >= 19) {
        constexpr int BN = 256;
        constexpr int BL = 6;
        std::vector<float> hgrid(BN * BN);
        std::vector<float> lgrid(BN * BN);
        std::vector<uint8_t> brgba(static_cast<size_t>(BN) * BN * BL * 4);
        for (int layer = 0; layer < BL; ++layer) {
            for (int y = 0; y < BN; ++y) {
                const float v = static_cast<float>(y) / BN;
                for (int x = 0; x < BN; ++x) {
                    const float u = static_cast<float>(x) / BN;
                    float h = 0.5f, leaf = 0.5f;
                    const float f_fine = fbm_tile(u, v, 14, 3, 7001u + layer * 97u);
                    const float vn = vnoise_tile(u, v, 64, 7101u + layer * 97u);
                    if (layer == 0) {
                        const float w0 = worley_tile(u, v, 9, 7201u);
                        const float w1 = worley_tile(u, v, 18, 7202u);
                        h = std::clamp(std::pow(std::clamp(w0 * 0.68f + w1 * 0.32f, 0.0f, 1.0f), 0.72f) *
                                       (0.78f + 0.28f * f_fine), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.64f + 0.36f * vn), 0.0f, 1.0f);
                    } else if (layer == 1) {
                        const float w0 = worley_tile(u, v, 16, 7301u);
                        const float star = 0.80f + 0.22f * std::sin((u * 8.0f + f_fine) * 6.28318f) *
                                           std::cos((v * 8.0f - f_fine) * 6.28318f);
                        h = std::clamp(std::pow(std::clamp((w0 * star - 0.16f) * 1.25f, 0.0f, 1.0f), 1.32f), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.48f + 0.52f * vn), 0.0f, 1.0f);
                    } else if (layer == 2) {
                        const float w0 = worley_tile(u, v, 14, 7401u);
                        const float g0 = fbm_tile(u, v, 5, 3, 7402u);
                        const float c = std::clamp((w0 - 0.30f) * 1.55f * (0.65f + 0.55f * g0), 0.0f, 1.0f);
                        h = std::clamp(std::pow(c, 1.10f) * (0.76f + 0.34f * vn), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.42f + 0.58f * vn), 0.0f, 1.0f);
                    } else if (layer == 3) {
                        const float w0 = worley_tile(u, v, 11, 7501u);
                        const float umb = 1.0f - std::pow(1.0f - std::clamp((w0 - 0.18f) * 1.32f, 0.0f, 1.0f), 2.15f);
                        h = std::clamp(umb * (0.76f + 0.26f * f_fine), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.56f + 0.44f * vnoise_tile(u, v, 96, 7505u)), 0.0f, 1.0f);
                    } else if (layer == 4) {
                        const float w0 = worley_tile(u, v, 26, 7601u);
                        h = std::clamp((w0 - 0.36f) * 1.72f * (0.72f + 0.36f * vn), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.45f + 0.55f * f_fine), 0.0f, 1.0f);
                    } else {
                        const float w0 = worley_tile(u * 1.25f, v * 0.85f, 18, 7701u);
                        const float w1 = worley_tile(u, v, 24, 7702u);
                        h = std::clamp(std::pow(std::clamp((w0 * 0.62f + w1 * 0.38f - 0.14f) * 1.28f, 0.0f, 1.0f), 0.95f) *
                                       (0.76f + 0.30f * f_fine), 0.0f, 1.0f);
                        leaf = std::clamp(h * (0.58f + 0.42f * vn), 0.0f, 1.0f);
                    }
                    hgrid[static_cast<size_t>(y) * BN + x] = h;
                    lgrid[static_cast<size_t>(y) * BN + x] = leaf;
                }
            }
            const size_t loff = static_cast<size_t>(layer) * BN * BN * 4;
            for (int y = 0; y < BN; ++y) {
                const int ym = (y + BN - 1) % BN, yp = (y + 1) % BN;
                for (int x = 0; x < BN; ++x) {
                    const int xm = (x + BN - 1) % BN, xp = (x + 1) % BN;
                    const float gx = hgrid[y * BN + xm] - hgrid[y * BN + xp];
                    const float gz = hgrid[yp * BN + x] - hgrid[ym * BN + x];
                    const size_t di = loff + (static_cast<size_t>(y) * BN + x) * 4;
                    brgba[di + 0] = static_cast<uint8_t>(std::clamp(0.5f + gx * 1.65f, 0.0f, 1.0f) * 255.0f + 0.5f);
                    brgba[di + 1] = static_cast<uint8_t>(std::clamp(0.5f + gz * 1.65f, 0.0f, 1.0f) * 255.0f + 0.5f);
                    brgba[di + 2] = static_cast<uint8_t>(std::clamp(hgrid[y * BN + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                    brgba[di + 3] = static_cast<uint8_t>(std::clamp(lgrid[y * BN + x], 0.0f, 1.0f) * 255.0f + 0.5f);
                }
            }
        }
        glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &canopy_biome_arr_);
        glTextureStorage3D(canopy_biome_arr_, 8, GL_RGBA8, BN, BN, BL);
        glTextureSubImage3D(canopy_biome_arr_, 0, 0, 0, 0, BN, BN, BL, GL_RGBA, GL_UNSIGNED_BYTE, brgba.data());
        glGenerateTextureMipmap(canopy_biome_arr_);
        glTextureParameteri(canopy_biome_arr_, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(canopy_biome_arr_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(canopy_biome_arr_, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(canopy_biome_arr_, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
}

GLuint CdlodTerrain::load_water_states() const {
    // Layout shared with tools/bake_water_states.py and cdlod_terrain.frag.
    constexpr int size = 128, frames = 48, states = 5, columns = 8;
    int w = 0, h = 0, channels = 0;
    unsigned char *pixels = stbi_load(water_states_path_.c_str(), &w, &h, &channels, 4);
    if (!pixels || w != columns * size || h != frames * states / columns * size) {
        std::fprintf(stderr, "[WATER] Offline wave atlas missing or invalid: %s\n", water_states_path_.c_str());
        stbi_image_free(pixels);
        return 0;
    }

    GLuint texture = 0;
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &texture);
    glTextureStorage3D(texture, 8, GL_RGBA8, size, size, frames * states);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, w);
    for (int layer = 0; layer < frames * states; ++layer) {
        const int x = layer % columns * size;
        const int y = layer / columns * size;
        glTextureSubImage3D(texture, 0, 0, 0, layer, size, size, 1, GL_RGBA,
                            GL_UNSIGNED_BYTE, pixels + (y * w + x) * 4);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    stbi_image_free(pixels);
    glTextureParameteri(texture, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(texture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTextureParameteri(texture, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glGenerateTextureMipmap(texture);
    std::printf("[WATER] Loaded four offline sea states and rain ripples (48 frames per state)\n");
    return texture;
}

bool CdlodTerrain::init(const std::string &asset_root, const std::string &shader_root) {
    asset_root_ = asset_root;
    water_states_path_ = asset_root + "/pbr/water_wave_states.png";
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &max_tex_units_);
    prog_ = compile_program_files(shader_root + "/cdlod_terrain.vert", shader_root + "/cdlod_terrain.frag");
    if (!prog_) return false;
    u_.vp              = glGetUniformLocation(prog_, "u_vp");
    u_.cam_alt         = glGetUniformLocation(prog_, "u_cam_alt_m");
    u_.cam_agl         = glGetUniformLocation(prog_, "u_cam_agl_m");
    u_.sun_dir         = glGetUniformLocation(prog_, "u_sun_dir");
    u_.haze_cool       = glGetUniformLocation(prog_, "u_haze_cool");
    u_.haze_warm       = glGetUniformLocation(prog_, "u_haze_warm");
    u_.haze_density    = glGetUniformLocation(prog_, "u_haze_density");
    u_.cloud_cov       = glGetUniformLocation(prog_, "u_cloud_cov");
    u_.time            = glGetUniformLocation(prog_, "u_time");
    u_.detail_strength = glGetUniformLocation(prog_, "u_detail_strength");
    u_.wind_en         = glGetUniformLocation(prog_, "u_wind_en");
    u_.quality         = glGetUniformLocation(prog_, "u_quality");
    u_.water_states_enabled = glGetUniformLocation(prog_, "u_water_states_enabled");
    u_.water_rain = glGetUniformLocation(prog_, "u_water_rain");
    u_.veg_detail      = glGetUniformLocation(prog_, "u_veg_detail");
    u_.season          = glGetUniformLocation(prog_, "u_season");
    u_.snowline_m      = glGetUniformLocation(prog_, "u_snowline_m");
    u_.grass_zone      = glGetUniformLocation(prog_, "u_grass_zone");
    u_.grass_zone_bounds = glGetUniformLocation(prog_, "u_grass_zone_bounds");
    u_.wx_env          = glGetUniformLocation(prog_, "u_wx_env");
    u_.debug_lod       = glGetUniformLocation(prog_, "u_debug_lod");
    u_.solver_cloud_shadow = glGetUniformLocation(prog_, "u_solver_cloud_shadow");
    u_.veg_fade        = glGetUniformLocation(prog_, "u_veg_fade");
    u_.sun_sh_enable   = glGetUniformLocation(prog_, "u_sun_shadow_enable");
    u_.sun_sh_vp       = glGetUniformLocation(prog_, "u_sun_shadow_vp");
    u_.sun_sh_bounds   = glGetUniformLocation(prog_, "u_sun_shadow_bounds");
    u_.dgpu_mats_enabled = glGetUniformLocation(prog_, "u_dgpu_mats_enabled");
    u_.canopy_biome_enabled = glGetUniformLocation(prog_, "u_canopy_biome_enabled");
    u_.anchor_latlon   = glGetUniformLocation(prog_, "u_anchor_latlon");

    if (!load_sat_array_16(asset_root + "/pbr/sat_detail_atlas.jpg")) return false;
    if (!load_cloud_vol_3d(asset_root + "/pbr/cloud_vol_3d.png")) return false;
    rock_albedo_tex_   = load_tex2d(asset_root + "/pbr/rock_albedo.jpg", true, true, true);
    rock_normal_tex_   = load_rock_normal_and_arm(asset_root + "/pbr/rock_normal.jpg", asset_root + "/pbr/rock_arm.jpg");
    grass_albedo_tex_  = load_tex2d(asset_root + "/pbr/grass_albedo.jpg", true, true, true);
    grass_normal_tex_  = load_tex2d(asset_root + "/pbr/grass_normal.jpg", false, true, true);
    gravel_albedo_tex_ = load_tex2d(asset_root + "/pbr/gravel_albedo.jpg", true, true, true);
    gravel_normal_tex_ = load_tex2d(asset_root + "/pbr/gravel_normal.jpg", false, true, true);
    lut_tex_           = load_tex2d(asset_root + "/pbr/lut_spain_photo.png", false, false, false);
    build_procedural_cloud_and_micro_tex();

    // Build single 33x33 unit UV grid mesh (instanced across all visible CDLOD quadtree leaves!)
    std::vector<Vec2> verts;
    verts.reserve(PATCH_N * PATCH_N);
    for (int y = 0; y < PATCH_N; y++) {
        for (int x = 0; x < PATCH_N; x++) {
            verts.push_back({static_cast<float>(x) / (PATCH_N - 1), static_cast<float>(y) / (PATCH_N - 1)});
        }
    }
    std::vector<uint16_t> idx;
    idx.reserve((PATCH_N - 1) * (PATCH_N - 1) * 6);
    for (int y = 0; y < PATCH_N - 1; y++) {
        for (int x = 0; x < PATCH_N - 1; x++) {
            uint16_t a = static_cast<uint16_t>(y * PATCH_N + x);
            uint16_t b = a + 1;
            uint16_t c = static_cast<uint16_t>(a + PATCH_N);
            uint16_t d = c + 1;
            // Counter-clockwise when viewed from +Y up (X=East, Z=-North => +y in UV goes -Z North)
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
            idx.push_back(b); idx.push_back(d); idx.push_back(c);
        }
    }
    index_count_ = static_cast<int>(idx.size());

    glCreateVertexArrays(1, &vao_);
    glCreateBuffers(1, &vbo_);
    glCreateBuffers(1, &ebo_);
    glCreateBuffers(3, inst_ssbo_);
    glNamedBufferStorage(vbo_, static_cast<GLsizeiptr>(verts.size() * sizeof(Vec2)), verts.data(), 0);
    glNamedBufferStorage(ebo_, static_cast<GLsizeiptr>(idx.size() * sizeof(uint16_t)), idx.data(), 0);
    for (int i = 0; i < 3; ++i) {
        glNamedBufferData(inst_ssbo_[i], static_cast<GLsizeiptr>(MAX_VISIBLE_NODES * sizeof(CdlodNodeGpu)), nullptr, GL_STREAM_DRAW);
    }

    glVertexArrayVertexBuffer(vao_, 0, vbo_, 0, sizeof(Vec2));
    glVertexArrayElementBuffer(vao_, ebo_);
    glEnableVertexArrayAttrib(vao_, 0);
    glVertexArrayAttribFormat(vao_, 0, 2, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(vao_, 0, 0);

    // Calibrated CDLOD distance bands (each level doubles cleanly -> smooth morphing from 320m quads to 163km horizon!)
    for (int l = 0; l <= AsyncTerrainStreamer::MAX_LOD; l++) {
        double quad_size = AsyncTerrainStreamer::WORLD_SPAN_M / static_cast<double>(1u << l);
        lod_ranges_[l] = static_cast<float>(quad_size * 2.55);
    }
    lod_ranges_[0] = 500000.0f;
    visible_.reserve(MAX_VISIBLE_NODES);
    return true;
}

void CdlodTerrain::release_dgpu_mat_arrays() {
    if (dgpu_mat_alb_arr_) { glDeleteTextures(1, &dgpu_mat_alb_arr_); dgpu_mat_alb_arr_ = 0; }
    if (dgpu_mat_nrm_arr_) { glDeleteTextures(1, &dgpu_mat_nrm_arr_); dgpu_mat_nrm_arr_ = 0; }
    dgpu_mats_attempted_ = false;
}

void CdlodTerrain::ensure_dgpu_mat_arrays() {
    if (dgpu_mats_attempted_ || max_tex_units_ < 18 || asset_root_.empty()) return;
    dgpu_mats_attempted_ = true;

    struct LayerSpec {
        const char *alb;
        const char *nrm;
        const char *arm;
    };
    static constexpr LayerSpec kLayers[4] = {
        {"/pbr/grass_albedo.jpg",  "/pbr/grass_normal.jpg",  "/pbr/grass_arm.jpg"},
        {"/pbr/gravel_albedo.jpg", "/pbr/gravel_normal.jpg", nullptr},
        {"/pbr/forest_albedo.jpg", "/pbr/forest_normal.jpg", "/pbr/forest_arm.jpg"},
        {"/pbr/farm_albedo.jpg",   "/pbr/farm_normal.jpg",   "/pbr/farm_arm.jpg"},
    };
    constexpr int kRes = 1024;
    int mips = 1;
    for (int m = kRes; m > 1; m >>= 1) ++mips;

    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &dgpu_mat_alb_arr_);
    glTextureStorage3D(dgpu_mat_alb_arr_, mips, GL_SRGB8_ALPHA8, kRes, kRes, 4);
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &dgpu_mat_nrm_arr_);
    glTextureStorage3D(dgpu_mat_nrm_arr_, mips, GL_RGBA8, kRes, kRes, 4);

    std::vector<uint8_t> alb_buf(static_cast<size_t>(kRes) * kRes * 4);
    std::vector<uint8_t> nrm_buf(static_cast<size_t>(kRes) * kRes * 4);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    for (int layer = 0; layer < 4; ++layer) {
        int aw = 0, ah = 0, ac = 0, nw = 0, nh = 0, nc = 0, mw = 0, mh = 0, mc = 0;
        unsigned char *apix = stbi_load((asset_root_ + kLayers[layer].alb).c_str(), &aw, &ah, &ac, 4);
        unsigned char *npix = stbi_load((asset_root_ + kLayers[layer].nrm).c_str(), &nw, &nh, &nc, 4);
        unsigned char *mpix = kLayers[layer].arm
            ? stbi_load((asset_root_ + kLayers[layer].arm).c_str(), &mw, &mh, &mc, 4)
            : nullptr;

        for (int y = 0; y < kRes; ++y) {
            for (int x = 0; x < kRes; ++x) {
                const size_t oi = (static_cast<size_t>(y) * kRes + x) * 4;
                uint8_t r = 128, g = 128, b = 128;
                if (apix && aw > 0 && ah > 0) {
                    const int sx = (x * aw) / kRes, sy = (y * ah) / kRes;
                    const unsigned char *p = apix + (static_cast<size_t>(sy) * aw + sx) * 4;
                    r = p[0]; g = p[1]; b = p[2];
                }
                uint8_t nx = 128, ny = 128;
                if (npix && nw > 0 && nh > 0) {
                    const int sx = (x * nw) / kRes, sy = (y * nh) / kRes;
                    const unsigned char *p = npix + (static_cast<size_t>(sy) * nw + sx) * 4;
                    nx = p[0]; ny = p[1];
                }
                const float luma = (0.299f * r + 0.587f * g + 0.114f * b) * (1.0f / 255.0f);
                uint8_t ao_b = static_cast<uint8_t>(std::clamp((0.68f + luma * 0.32f) * 255.0f, 96.0f, 255.0f));
                uint8_t rough_b = (layer == 1) ? 215 : 228;
                if (mpix && mw > 0 && mh > 0) {
                    const int sx = (x * mw) / kRes, sy = (y * mh) / kRes;
                    const unsigned char *p = mpix + (static_cast<size_t>(sy) * mw + sx) * 4;
                    ao_b = p[0];
                    rough_b = p[1];
                }
                const float ao01 = ao_b * (1.0f / 255.0f);
                const float h01 = std::clamp(0.45f * luma + 0.55f * ao01, 0.0f, 1.0f);
                alb_buf[oi + 0] = r; alb_buf[oi + 1] = g; alb_buf[oi + 2] = b;
                alb_buf[oi + 3] = static_cast<uint8_t>(h01 * 255.0f + 0.5f);
                nrm_buf[oi + 0] = nx; nrm_buf[oi + 1] = ny;
                nrm_buf[oi + 2] = ao_b; nrm_buf[oi + 3] = rough_b;
            }
        }
        if (apix) stbi_image_free(apix);
        if (npix) stbi_image_free(npix);
        if (mpix) stbi_image_free(mpix);
        glTextureSubImage3D(dgpu_mat_alb_arr_, 0, 0, 0, layer, kRes, kRes, 1, GL_RGBA, GL_UNSIGNED_BYTE, alb_buf.data());
        glTextureSubImage3D(dgpu_mat_nrm_arr_, 0, 0, 0, layer, kRes, kRes, 1, GL_RGBA, GL_UNSIGNED_BYTE, nrm_buf.data());
    }

    for (GLuint t : {dgpu_mat_alb_arr_, dgpu_mat_nrm_arr_}) {
        glGenerateTextureMipmap(t);
        glTextureParameteri(t, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTextureParameteri(t, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(t, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(t, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTextureParameterf(t, GL_TEXTURE_MAX_ANISOTROPY, 4.0f);
    }
    std::printf("[TERRAIN] Loaded dGPU 4-biome PBR+height material arrays (grass/gravel/forest/farm)\n");
}

void CdlodTerrain::shutdown() {
    if (prog_) { glDeleteProgram(prog_); prog_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (ebo_) { glDeleteBuffers(1, &ebo_); ebo_ = 0; }
    for (GLuint &b : inst_ssbo_) { if (b) { glDeleteBuffers(1, &b); b = 0; } }
    auto del_tex = [](GLuint &t) { if (t) { glDeleteTextures(1, &t); t = 0; } };
    release_dgpu_mat_arrays();
    del_tex(water_states_tex_);
    water_states_load_attempted_ = false;
    del_tex(sat_array_tex_);
    del_tex(rock_albedo_tex_);
    del_tex(rock_normal_tex_);
    del_tex(grass_albedo_tex_);
    del_tex(grass_normal_tex_);
    del_tex(gravel_albedo_tex_);
    del_tex(gravel_normal_tex_);
    del_tex(cloud_noise_tex_);
    del_tex(cloud_vol_tex_);
    del_tex(cloud_detail_tex_);
    del_tex(micro_detail_tex_);
    del_tex(canopy_biome_arr_);
    del_tex(lut_tex_);
}

void CdlodTerrain::select_node(
    AsyncTerrainStreamer &streamer,
    QuadKey k,
    int parent_slice,
    float parent_uv_x, float parent_uv_y,
    const Frustum &frustum,
    double cam_e, double cam_n, double cam_alt, double cam_agl,
    double pred_e, double pred_n,
    int max_desired_lod,
    float now_sec,
    bool is_prefetch_only,
    int draw_limit
) {
    double ce = 0.0, cn = 0.0, hs = 0.0;
    AsyncTerrainStreamer::quad_bounds_en(k, ce, cn, hs);
    double size = hs * 2.0;

    // Camera-relative world AABB (+X = East, +Y = Up, -Z = North) with generous elevation range [-100 .. 3600 m]
    float min_x = static_cast<float>(ce - hs - cam_e);
    float max_x = static_cast<float>(ce + hs - cam_e);
    float min_z = static_cast<float>(-(cn + hs - cam_n));
    float max_z = static_cast<float>(-(cn - hs - cam_n));
    // Bound the curvature at the farthest corner as well as the closest
    // point so the frustum cannot discard a patch that bends into view.
    double d_e = std::max(0.0, std::abs(ce - cam_e) - hs);
    double d_n = std::max(0.0, std::abs(cn - cam_n) - hs);
    double horiz_d = std::hypot(d_e, d_n);
    const double far_e = std::abs(ce - cam_e) + hs;
    const double far_n = std::abs(cn - cam_n) + hs;
    const float far_drop = static_cast<float>((far_e * far_e + far_n * far_n) / (2.0 * 6378137.0));
    const float min_y = static_cast<float>(-230.0 - cam_alt) - far_drop;
    float max_y = static_cast<float>(3600.0 - cam_alt) + 80.0f;

    bool in_frustum = frustum.intersects_aabb({min_x, min_y, min_z}, {max_x, max_y, max_z});

    // Velocity-predictive distance (streams tiles ahead of flight path BEFORE camera enters their LOD band!)
    double pe = std::max(0.0, std::abs(ce - pred_e) - hs);
    double pn = std::max(0.0, std::abs(cn - pred_n) - hs);
    double pred_d = std::hypot(pe, pn);

    const double vx = pred_e - cam_e;
    const double vn = pred_n - cam_n;
    const double v_len = std::hypot(vx, vn);
    const double tx_len = std::hypot(ce - cam_e, cn - cam_n);
    const bool behind_cam = (v_len > 15.0 && tx_len > 1.0) &&
                            (((ce - cam_e) * vx + (cn - cam_n) * vn) < -0.15 * v_len * tx_len);

    // Maintain high-LOD terrain prefetch along the aircraft heading/track ahead even when
    // pitching down into the cockpit or orbiting around the airframe.
    const bool headroom = streamer.resident_pages() < streamer.max_pages() - 48;
    const double ahead_span = std::clamp(v_len * 1.25, 1600.0, 2800.0);
    const double dir_e = (v_len > 1.0) ? (vx / v_len) : 0.0;
    const double dir_n = (v_len > 1.0) ? (vn / v_len) : 0.0;
    auto ray_dist = [&](double pe, double pn, double phs) {
        if (v_len <= 15.0) return std::hypot(std::max(0.0, std::abs(pe - cam_e) - phs),
                                             std::max(0.0, std::abs(pn - cam_n) - phs));
        const double proj = std::clamp((pe - cam_e) * dir_e + (pn - cam_n) * dir_n, 0.0, ahead_span);
        return std::hypot(std::max(0.0, std::abs(pe - (cam_e + dir_e * proj)) - phs),
                          std::max(0.0, std::abs(pn - (cam_n + dir_n * proj)) - phs));
    };
    const double ray_d = ray_dist(ce, cn, hs);
    const bool in_ahead_corridor = headroom && (v_len > 15.0) &&
        (ray_d < std::max(450.0, size * 0.55)) && (horiz_d < ahead_span + 600.0);
    const double eff_pred_d = in_ahead_corridor ? ray_d : pred_d;

    if (!in_frustum && !is_prefetch_only) {
        const int off_max_lod = in_ahead_corridor
            ? max_desired_lod
            : ((headroom && horiz_d < 900.0) ? 6 : 5);
        if (k.lod > off_max_lod ||
            (!in_ahead_corridor && ((behind_cam && horiz_d > size && horiz_d > 900.0) || pred_d > lod_ranges_[k.lod])) ||
            (in_ahead_corridor && std::hypot(ray_d, std::max(0.0, cam_agl) * 0.45) > lod_ranges_[k.lod])) return;
        is_prefetch_only = true;
    }

    const bool visible_here = in_frustum && !is_prefetch_only;
    float importance = static_cast<float>(size / std::max(40.0, horiz_d + std::max(0.0, cam_agl) * 0.35));
    if (horiz_d < 2500.0) importance += static_cast<float>(5000.0 / (1.0 + horiz_d * 0.004));
    if (in_ahead_corridor) importance = std::max(importance, static_cast<float>(2800.0 / (1.0 + horiz_d * 0.003)));

    float fade = 1.0f;
    int my_slice = streamer.find_resident(k.pack(), now_sec, visible_here ? &fade : nullptr, visible_here, importance);
    if (my_slice < 0) {
        float prio = 0.0f;
        if (k.lod <= 2) {
            prio = 20000.0f / static_cast<float>(k.lod + 1);
        } else if (visible_here) {
            prio = 1800.0f +
                   static_cast<float>(8000.0 / (1.0 + horiz_d * 0.002 + std::max(0.0, pred_d - horiz_d) * 0.0005)) +
                   static_cast<float>(10 - k.lod) * 35.0f;
            prio += static_cast<float>(std::clamp(horiz_d - pred_d, 0.0, 500.0) * 2.0);
            if (cam_agl < 250.0 && k.lod >= 8) prio += 1200.0f;
        } else if (in_ahead_corridor) {
            prio = 1150.0f +
                   static_cast<float>(2600.0 / (1.0 + horiz_d * 0.002 + ray_d * 0.005)) +
                   static_cast<float>(10 - k.lod) * 25.0f;
        } else {
            prio = 140.0f + static_cast<float>(size / std::max(100.0, pred_d * 1.2 + horiz_d * 0.5));
        }
        streamer.request_page(k.pack(), prio);
        stats_.prefetch_requests++;
        return; // Parent will gracefully render this quadrant with ZERO cracks or blank holes!
    }

    // Distance metric for splitting (uses actual camera AGL, not MSL, so high Pyrenees valleys get sharp L8/L9!)
    double dist_cam = std::hypot(horiz_d, std::max(0.0, cam_agl) * 0.45);
    const int max_prefetch_lod = (visible_here || in_ahead_corridor) ? max_desired_lod : std::min(max_desired_lod, 5);
    const bool room_for_children = draw_limit - static_cast<int>(visible_.size()) >= 4;
    const bool parent_settled = (fade >= 0.98f || fade < 0.0f);
    bool want_split_render = visible_here && room_for_children && parent_settled &&
        (k.lod < max_desired_lod) && (dist_cam < lod_ranges_[k.lod + 1]);
    bool want_split_prefetch = (is_prefetch_only || room_for_children) &&
        (k.lod < max_prefetch_lod) && (eff_pred_d < lod_ranges_[k.lod + 1] * 1.10);

    if (want_split_render || want_split_prefetch) {
        // Check if all 4 children are resident before splitting visually (atomic quad split = ZERO T-junction gaps!)
        int child_slices[4];
        int ready_count = 0;
        for (int ci = 0; ci < 4; ci++) {
            uint16_t cx = static_cast<uint16_t>(k.qx * 2 + (ci & 1));
            uint16_t cy = static_cast<uint16_t>(k.qy * 2 + (ci >> 1));
            QuadKey ck{static_cast<uint8_t>(k.lod + 1), cx, cy};
            child_slices[ci] = streamer.find_resident(ck.pack(), now_sec, nullptr, want_split_render, importance * 1.05f);
            if (child_slices[ci] >= 0) ++ready_count;
        }
        bool all_children_ready = (ready_count == 4);
        if (!all_children_ready) {
            float sibling_boost = (want_split_render && ready_count > 0) ? 1600.0f : 0.0f;
            for (int ci = 0; ci < 4; ci++) {
                if (child_slices[ci] >= 0) continue;
                uint16_t cx = static_cast<uint16_t>(k.qx * 2 + (ci & 1));
                uint16_t cy = static_cast<uint16_t>(k.qy * 2 + (ci >> 1));
                QuadKey ck{static_cast<uint8_t>(k.lod + 1), cx, cy};
                double cce = 0.0, ccn = 0.0, chs = 0.0;
                AsyncTerrainStreamer::quad_bounds_en(ck, cce, ccn, chs);
                double cd_pred = std::hypot(std::max(0.0, std::abs(cce - pred_e) - chs), std::max(0.0, std::abs(ccn - pred_n) - chs));
                double cd_cam = std::hypot(std::max(0.0, std::abs(cce - cam_e) - chs), std::max(0.0, std::abs(ccn - cam_n) - chs));
                float prio = 0.0f;
                if (ck.lod <= 2) {
                    prio = 20000.0f / static_cast<float>(ck.lod + 1);
                } else if (want_split_render) {
                    prio = 1800.0f + sibling_boost +
                           static_cast<float>(8000.0 / (1.0 + cd_cam * 0.002 + std::max(0.0, cd_pred - cd_cam) * 0.0005)) +
                           static_cast<float>(std::max(1, 11 - ck.lod)) * 35.0f;
                    prio += static_cast<float>(std::clamp(cd_cam - cd_pred, 0.0, 500.0) * 2.0);
                    if (cam_agl < 250.0 && ck.lod >= 8) prio += 1200.0f;
                } else if (headroom && v_len > 15.0 && cd_cam < ahead_span + 600.0) {
                    const double c_ray_d = ray_dist(cce, ccn, chs);
                    if (c_ray_d < std::max(450.0, chs * 1.1)) {
                        prio = 1150.0f +
                               static_cast<float>(2600.0 / (1.0 + cd_cam * 0.002 + c_ray_d * 0.005)) +
                               static_cast<float>(std::max(1, 11 - ck.lod)) * 25.0f;
                    } else {
                        prio = 140.0f + static_cast<float>((chs * 2.0) / std::max(80.0, cd_pred * 1.2 + cd_cam * 0.5));
                    }
                } else {
                    prio = 140.0f + static_cast<float>((chs * 2.0) / std::max(80.0, cd_pred * 1.2 + cd_cam * 0.5));
                }
                streamer.request_page(ck.pack(), prio);
                stats_.prefetch_requests++;
            }
        }

        if (want_split_render && all_children_ready) {
            // Reserve a draw slot for each remaining sibling. If the limit
            // is tight, the sibling keeps its coarser patch and still draws.
            const int nearest = (cam_e >= ce ? 1 : 0) | (cam_n >= cn ? 2 : 0);
            const int nearer_axis = std::abs(cam_e - ce) < std::abs(cam_n - cn) ? 1 : 2;
            const int order[] = {nearest, nearest ^ nearer_axis, nearest ^ (nearer_axis ^ 3), nearest ^ 3};
            for (int rank = 0; rank < 4; rank++) {
                const int ci = order[rank];
                uint16_t cx = static_cast<uint16_t>(k.qx * 2 + (ci & 1));
                uint16_t cy = static_cast<uint16_t>(k.qy * 2 + (ci >> 1));
                QuadKey ck{static_cast<uint8_t>(k.lod + 1), cx, cy};
                select_node(
                    streamer, ck, my_slice,
                    (ci & 1) ? 0.5f : 0.0f, (ci >> 1) ? 0.5f : 0.0f,
                    frustum, cam_e, cam_n, cam_alt, cam_agl, pred_e, pred_n,
                    max_desired_lod, now_sec, false, draw_limit - (3 - rank)
                );
            }
            return;
        }
        if (is_prefetch_only && all_children_ready) {
            for (int ci = 0; ci < 4; ci++) {
                uint16_t cx = static_cast<uint16_t>(k.qx * 2 + (ci & 1));
                uint16_t cy = static_cast<uint16_t>(k.qy * 2 + (ci >> 1));
                QuadKey ck{static_cast<uint8_t>(k.lod + 1), cx, cy};
                select_node(
                    streamer, ck, my_slice,
                    (ci & 1) ? 0.5f : 0.0f, (ci >> 1) ? 0.5f : 0.0f,
                    frustum, cam_e, cam_n, cam_alt, cam_agl, pred_e, pred_n,
                    max_desired_lod, now_sec, true, draw_limit
                );
            }
            return;
        }
    }

    if (is_prefetch_only || !in_frustum) return;

    CdlodNodeGpu inst{};
    inst.min_e_rel = static_cast<float>(ce - hs - cam_e);
    inst.min_n_rel = static_cast<float>(cn - hs - cam_n);
    inst.size_m = static_cast<float>(size);
    // Wide smooth geomorph zone (0.48..0.98) -> buttery continuous vertex & texture transitions!
    inst.morph_end = lod_ranges_[k.lod] * 0.98f;
    inst.morph_start = lod_ranges_[k.lod] * 0.48f;
    inst.page_slice = static_cast<float>(my_slice);
    inst.parent_slice = static_cast<float>(parent_slice >= 0 ? parent_slice : my_slice);
    inst.fade_in = (parent_slice >= 0) ? fade : 1.0f;
    inst.parent_uv_off_x = parent_uv_x;
    inst.parent_uv_off_y = parent_uv_y;
    inst.world_min_e = static_cast<float>(ce - hs);
    inst.world_min_n = static_cast<float>(cn - hs);
    visible_.push_back(inst);
    if (k.lod > stats_.max_active_lod) stats_.max_active_lod = k.lod;
    if (k.lod < 12) stats_.visible_by_lod[k.lod]++;
}

void CdlodTerrain::set_anisotropy(int max_aniso) {
    float max_hw = 1.0f;
    glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &max_hw);
    const float a = std::clamp(static_cast<float>(max_aniso), 1.0f, max_hw);
    for (GLuint t : {sat_array_tex_, rock_albedo_tex_, rock_normal_tex_, grass_albedo_tex_,
                     grass_normal_tex_, gravel_albedo_tex_, gravel_normal_tex_, dgpu_mat_alb_arr_, dgpu_mat_nrm_arr_}) {
        if (t) glTextureParameterf(t, GL_TEXTURE_MAX_ANISOTROPY, a);
    }
}

void CdlodTerrain::update_and_render(
    AsyncTerrainStreamer &streamer,
    const Mat4 &vp,
    const Frustum &frustum,
    double cam_east_m, double cam_north_m, double cam_alt_m, double cam_agl_m,
    double vel_east_mps, double vel_north_mps,
    const Vec3 &sun_dir,
    const Vec3 &haze_cool, const Vec3 &haze_warm,
    float haze_density, float cloud_coverage, float time_sec,
    const Vec2 &wind_en_mps, GLuint refl_env_tex, int quality,
    int season, float snowline_m, int lod_distance_percent,
    const TerrainGrassZone &grass_zone,
    const Vec4 &wx_env,
    int terrain_detail,
    int veg_detail,
    float lod_scale,
    float debug_lod_alpha,
    GLuint sun_sh_tex, const Mat4 *sun_sh_vp, Vec4 sun_sh_bounds, float water_rain_mm_hr,
    double fwd_east, double fwd_north,
    double anchor_lat, double anchor_lon
) {
    visible_.clear();
    stats_ = {};

    // Lookahead follows flight velocity when airborne and aircraft nose/camera heading when slow or parked.
    const double spd = std::hypot(vel_east_mps, vel_north_mps);
    const double fwd_len = std::hypot(fwd_east, fwd_north);
    double dir_e = (spd > 0.5) ? (vel_east_mps / spd) : 0.0;
    double dir_n = (spd > 0.5) ? (vel_north_mps / spd) : 0.0;
    if (fwd_len > 1e-4) {
        const double fe = fwd_east / fwd_len, fn = fwd_north / fwd_len;
        const double vel_w = (spd > 15.0) ? 1.0 : ((spd > 3.0) ? (spd - 3.0) / 12.0 : 0.0);
        const double be = fe * (1.0 - vel_w) + dir_e * vel_w;
        const double bn = fn * (1.0 - vel_w) + dir_n * vel_w;
        const double blen = std::hypot(be, bn);
        if (blen > 1e-4) { dir_e = be / blen; dir_n = bn / blen; }
    }
    const double lookahead_s = std::clamp(4.0 + spd * 0.11, 4.0, 24.0);
    const double lookahead_dist = (spd > 6.0 || dir_e != 0.0 || dir_n != 0.0)
        ? std::max(900.0, spd * lookahead_s) : 0.0;
    const double pred_e = cam_east_m + dir_e * lookahead_dist;
    const double pred_n = cam_north_m + dir_n * lookahead_dist;

    const int eff_t = (terrain_detail < 0) ? quality : std::clamp(terrain_detail, 0, 3);
    const int eff_v = (veg_detail < 0) ? quality : std::clamp(veg_detail, 0, 3);

    // Keep F1 Balanced strictly <= L9 for Renoir 60 FPS gate; allow L10 (160m, 0.3125m/px) closeup on F2/F3.
    int max_lod = AsyncTerrainStreamer::MAX_LOD;
    if (cam_agl_m > 2200.0) max_lod = std::min(max_lod, 7);
    else if (cam_agl_m > 1150.0) max_lod = std::min(max_lod, 8);
    else if (quality == 0 || eff_t < 2 || cam_agl_m > (quality >= 2 ? 580.0 : 360.0)) max_lod = std::min(max_lod, 9);

    const float profile_scale = quality == 0 ? 2.25f : (quality == 1 ? 2.80f : 3.45f);
    const float distance_scale = std::clamp(lod_distance_percent, 75, MAX_LOD_DISTANCE_PERCENT) / 100.0f;
    const float fine_scale = std::clamp(lod_scale, 0.90f, 1.0f);
    for (int l = 1; l <= AsyncTerrainStreamer::MAX_LOD; l++) {
        const double quad_size = AsyncTerrainStreamer::WORLD_SPAN_M / static_cast<double>(1u << l);
        const float refinement = l >= 7 ? fine_scale : 1.0f;
        const float eff_dist_scale = (l >= 10) ? std::min(distance_scale, quality >= 2 ? 1.65f : 1.35f) : distance_scale;
        lod_ranges_[l] = static_cast<float>(quad_size * profile_scale * eff_dist_scale * refinement);
    }

    const int draw_limit = quality > 0 && lod_distance_percent > 200 ? MAX_VISIBLE_NODES : 512;
    select_node(
        streamer, QuadKey{0, 0, 0}, -1, 0.0f, 0.0f,
        frustum, cam_east_m, cam_north_m, cam_alt_m, cam_agl_m, pred_e, pred_n,
        max_lod, time_sec, false, draw_limit
    );
    stats_.visible_nodes = static_cast<int>(visible_.size());
    if (visible_.empty()) return;

    // Sort front-to-back so hardware Early-Z rejects occluded back-slopes in mountainous terrain.
    std::sort(visible_.begin(), visible_.end(), [](const CdlodNodeGpu &a, const CdlodNodeGpu &b) {
        const float ax = a.min_e_rel + a.size_m * 0.5f;
        const float az = a.min_n_rel + a.size_m * 0.5f;
        const float bx = b.min_e_rel + b.size_m * 0.5f;
        const float bz = b.min_n_rel + b.size_m * 0.5f;
        return (ax * ax + az * az) < (bx * bx + bz * bz);
    });

    inst_ring_ = (inst_ring_ + 1) % 3;
    glNamedBufferSubData(inst_ssbo_[inst_ring_], 0, static_cast<GLsizeiptr>(visible_.size() * sizeof(CdlodNodeGpu)), visible_.data());

    glUseProgram(prog_);
    glUniformMatrix4fv(u_.vp, 1, GL_FALSE, vp.m);
    glUniform1f(u_.cam_alt, static_cast<float>(cam_alt_m));
    glUniform1f(u_.cam_agl, static_cast<float>(cam_agl_m));
    glUniform3f(u_.sun_dir, sun_dir.x, sun_dir.y, sun_dir.z);
    glUniform3f(u_.haze_cool, haze_cool.x, haze_cool.y, haze_cool.z);
    glUniform3f(u_.haze_warm, haze_warm.x, haze_warm.y, haze_warm.z);
    glUniform1f(u_.haze_density, haze_density);
    glUniform1f(u_.cloud_cov, cloud_coverage);
    glUniform1f(u_.time, time_sec);
    const bool hq_water = quality >= 1 && eff_t >= 2;
    if (hq_water && !water_states_load_attempted_) {
        water_states_load_attempted_ = true;
        water_states_tex_ = load_water_states();
    } else if (!hq_water && water_states_tex_ != 0) {
        glDeleteTextures(1, &water_states_tex_);
        water_states_tex_ = 0;
        water_states_load_attempted_ = false;
    }
    glUniform1i(u_.water_states_enabled, hq_water && water_states_tex_ != 0);
    if (hq_water) glUniform1f(u_.water_rain, water_rain_mm_hr);
    if (hq_water && water_states_tex_) glBindTextureUnit(15, water_states_tex_);

    const bool use_dgpu_mats = (quality >= 1 && eff_t >= 2);
    if (use_dgpu_mats) ensure_dgpu_mat_arrays();
    else release_dgpu_mat_arrays();
    if (u_.dgpu_mats_enabled >= 0) {
        glUniform1i(u_.dgpu_mats_enabled, (use_dgpu_mats && dgpu_mat_alb_arr_ && dgpu_mat_nrm_arr_) ? 1 : 0);
    }
    if (use_dgpu_mats && dgpu_mat_alb_arr_ && dgpu_mat_nrm_arr_) {
        glBindTextureUnit(16, dgpu_mat_alb_arr_);
        glBindTextureUnit(17, dgpu_mat_nrm_arr_);
    }

    glUniform1f(u_.detail_strength, eff_t == 0 ? 0.94f : (eff_t >= 3 ? 1.12f : 1.02f));
    glUniform2f(u_.wind_en, wind_en_mps.x, wind_en_mps.y);
    glUniform1i(u_.quality, eff_t);
    // F3 computes one authoritative cloud shadow in the post pass from the
    // published solver field; the legacy per-terrain noise approximation is
    // suppressed there so surfaces are never shaded twice.
    if (u_.solver_cloud_shadow >= 0) glUniform1i(u_.solver_cloud_shadow, quality >= 2 ? 1 : 0);
    if (u_.veg_detail >= 0) glUniform1i(u_.veg_detail, eff_v);
    if (u_.veg_fade >= 0) {
        const Vec4 vf = AirfieldVegetation::fade_params(eff_v);
        glUniform4f(u_.veg_fade, vf.x, vf.y, vf.z, vf.w);
    }
    const bool use_rt_sh = (quality >= 1 && sun_sh_tex != 0 && sun_sh_vp != nullptr && sun_sh_bounds.w > 0.5f);
    if (u_.sun_sh_enable >= 0) glUniform1i(u_.sun_sh_enable, use_rt_sh ? 1 : 0);
    if (use_rt_sh) {
        if (u_.sun_sh_vp >= 0) glUniformMatrix4fv(u_.sun_sh_vp, 1, GL_FALSE, sun_sh_vp->m);
        if (u_.sun_sh_bounds >= 0) glUniform4f(u_.sun_sh_bounds, sun_sh_bounds.x, sun_sh_bounds.y, sun_sh_bounds.z, sun_sh_bounds.w);
        glBindTextureUnit(14, sun_sh_tex);
    }
    glUniform1i(u_.season, std::clamp(season, 0, 3));
    glUniform1f(u_.snowline_m, std::clamp(snowline_m, 1000.0f, 5000.0f));
    glUniform4f(u_.grass_zone, grass_zone.center_en.x, grass_zone.center_en.y,
                grass_zone.axis_en.x, grass_zone.axis_en.y);
    glUniform4f(u_.grass_zone_bounds, grass_zone.half_length_m, grass_zone.outer_half_width_m,
                grass_zone.runway_half_width_m, grass_zone.grass_runway ? 1.0f : 0.0f);
    glUniform4f(u_.wx_env, wx_env.x, wx_env.y, wx_env.z, wx_env.w);
    if (u_.debug_lod >= 0) glUniform1f(u_.debug_lod, std::clamp(debug_lod_alpha, 0.0f, 1.0f));

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, inst_ssbo_[inst_ring_]);
    glBindTextureUnit(0, streamer.height_array_tex());
    glBindTextureUnit(1, streamer.ortho_array_tex());
    glBindTextureUnit(2, streamer.norm_array_tex());
    glBindTextureUnit(3, streamer.surf_array_tex());
    glBindTextureUnit(4, sat_array_tex_);
    glBindTextureUnit(5, rock_albedo_tex_);
    glBindTextureUnit(6, rock_normal_tex_);
    glBindTextureUnit(7, cloud_noise_tex_);
    glBindTextureUnit(8, micro_detail_tex_);
    glBindTextureUnit(9, grass_albedo_tex_);
    glBindTextureUnit(10, grass_normal_tex_);
    glBindTextureUnit(11, gravel_normal_tex_);
    glBindTextureUnit(12, gravel_albedo_tex_);
    glBindTextureUnit(13, refl_env_tex ? refl_env_tex : rock_albedo_tex_);
    if (u_.anchor_latlon >= 0) {
        glUniform2f(u_.anchor_latlon, static_cast<float>(anchor_lat), static_cast<float>(anchor_lon));
    }
    if (u_.canopy_biome_enabled >= 0) {
        glUniform1i(u_.canopy_biome_enabled, canopy_biome_arr_ ? 1 : 0);
    }
    if (canopy_biome_arr_) {
        glBindTextureUnit(18, canopy_biome_arr_);
    }

    glBindVertexArray(vao_);
    glDrawElementsInstanced(GL_TRIANGLES, index_count_, GL_UNSIGNED_SHORT, nullptr, static_cast<GLsizei>(visible_.size()));
    glBindVertexArray(0);
}

} // namespace nsim
