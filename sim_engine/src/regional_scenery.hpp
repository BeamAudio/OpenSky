#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nsim {

// Approximate scenery transition, not an administrative or habitat boundary.
inline constexpr double kBasqueWest = -3.50;
inline constexpr double kBasqueEast = -1.72;
inline constexpr double kBasqueSouth = 42.88;

inline bool in_basque_atlantic_zone(double latitude, double longitude) {
    return latitude >= kBasqueSouth && longitude >= kBasqueWest && longitude <= kBasqueEast;
}

// Values are shared with the baked city shader. Basque scenery uses selector 1.
enum class CatalanScenery : unsigned char {
    Default = 0,
    Pyrenees = 2,
    FishingVillage = 3,
    Emporda = 4,
    Eixample = 5,
    EbroDelta = 6,
    Inland = 7,
    Poblenou = 8,
};

inline bool is_catalan_scenery_pack(std::string_view id) {
    return id == "es_catalonia_coast" || id == "es_catalonia_pyrenees";
}

struct SceneryArea {
    double south, west, north, east;

    bool contains(double lat, double lon) const {
        return lat >= south && lat <= north && lon >= west && lon <= east;
    }
};

inline constexpr SceneryArea kEbroDelta{40.54, 0.57, 40.84, 0.91};
inline constexpr SceneryArea kPoblenou{40.641, 0.681, 40.650, 0.693};
inline constexpr SceneryArea kCatalanHighCountry{42.20, 0.44, 42.78, 2.58};
inline constexpr SceneryArea kBarcelonaEixample{41.372, 2.136, 41.421, 2.184};

inline CatalanScenery catalan_scenery(double lat, double lon) {
    // Approximate village cores, rather than a single coastal strip that
    // would repaint inland estates, modern hotels, and whole resort towns.
    constexpr SceneryArea fishing_villages[] = {
        {42.281, 3.269, 42.295, 3.289}, // Cadaqués
        {42.120, 3.127, 42.131, 3.139}, // Old L'Escala
        {41.951, 3.220, 41.959, 3.231}, // Sa Tuna
        {41.913, 3.204, 41.924, 3.217}, // Tamariu
        {41.891, 3.188, 41.900, 3.202}, // Llafranc
        {41.884, 3.177, 41.894, 3.190}, // Calella de Palafrugell
        {41.860, 3.145, 41.868, 3.158}, // S'Alguer and the old fishing huts
    };
    constexpr SceneryArea stone_villages[] = {
        {41.943, 3.139, 41.949, 3.151}, // Historic Pals
        {41.973, 3.086, 41.983, 3.096}, // Peratallada
        {41.989, 3.106, 41.996, 3.117}, // Palau-sator
        {41.994, 3.066, 42.005, 3.081}, // Ullastret
        {41.970, 2.996, 41.982, 3.009}, // Monells
    };
    for (const auto &area : fishing_villages)
        if (area.contains(lat, lon)) return CatalanScenery::FishingVillage;
    for (const auto &area : stone_villages)
        if (area.contains(lat, lon)) return CatalanScenery::Emporda;
    if (kBarcelonaEixample.contains(lat, lon)) return CatalanScenery::Eixample;
    if (kPoblenou.contains(lat, lon)) return CatalanScenery::Poblenou;
    if (kEbroDelta.contains(lat, lon)) return CatalanScenery::EbroDelta;
    if (kCatalanHighCountry.contains(lat, lon)) return CatalanScenery::Pyrenees;
    return CatalanScenery::Inland;
}

inline bool in_catalan_maritime_woodland(double lat, double lon, float elevation) {
    // Use elevation and the coastal range as a broad habitat proxy. Canopy
    // placement itself remains in the pack's LiDAR and land-cover masks.
    return elevation < 440.0f &&
        ((lat >= 41.60 && lon >= 2.73) || (lat >= 41.16 && lat < 41.60 && lon >= 1.77) ||
         (lat < 41.16 && lon >= 0.86));
}

struct RegionStyleZone {
    SceneryArea area{};
    float min_elev = -500.0f;
    float max_elev = 9000.0f;
    uint8_t scenery_style = 7;
    uint8_t road_style = 0;
};

struct RegionVegZone {
    SceneryArea area{};
    float min_elev = -500.0f;
    float max_elev = 9000.0f;
    uint8_t sp0 = 0;
    uint8_t sp1 = 1;
    uint8_t sp2 = 2;
    float w0 = 0.50f;
    float w1 = 0.35f;
};

struct RegionLandmarkPart {
    enum Kind : uint8_t { Box = 0, Cyl = 1, Dome = 2, GableRoof = 3 } kind = Box;
    float cx = 0.0f, y0 = 0.0f, cz = 0.0f;
    float p0 = 1.0f, p1 = 1.0f, p2 = 1.0f;
    float r = 0.40f, g = 0.40f, b = 0.40f;
    float rough = 0.80f, metal = 0.0f, emiss = 0.30f;
    float wr = 0.40f, wg = 0.40f, wb = 0.40f;
    int rings = 5, segs = 12;
};

struct RegionLandmark {
    std::string name;
    double lat = 0.0, lon = 0.0;
    float yaw_deg = 0.0f, y_offset = 0.0f, excl_radius_m = 24.0f;
    std::vector<RegionLandmarkPart> parts;
};

struct RegionStyleData {
    bool loaded = false;
    uint8_t default_zone = 7;
    uint8_t default_road_style = 0;
    std::vector<RegionStyleZone> zones;
    std::vector<RegionVegZone> veg_zones;
    std::vector<RegionLandmark> landmarks;

    uint8_t resolve_scenery(double lat, double lon, float elev) const {
        for (const auto &z : zones) {
            if (z.area.contains(lat, lon) && elev >= z.min_elev && elev <= z.max_elev) {
                return z.scenery_style;
            }
        }
        return default_zone;
    }

    int resolve_road_style(double lat, double lon, float elev) const {
        for (const auto &z : zones) {
            if (z.area.contains(lat, lon) && elev >= z.min_elev && elev <= z.max_elev) {
                return static_cast<int>(z.road_style);
            }
        }
        return static_cast<int>(default_road_style);
    }

    int resolve_species(double lat, double lon, float elev, float pick) const {
        for (const auto &v : veg_zones) {
            if (v.area.contains(lat, lon) && elev >= v.min_elev && elev <= v.max_elev) {
                if (pick < v.w0) return static_cast<int>(v.sp0);
                if (pick < v.w0 + v.w1) return static_cast<int>(v.sp1);
                return static_cast<int>(v.sp2);
            }
        }
        return -1;
    }
};

} // namespace nsim
