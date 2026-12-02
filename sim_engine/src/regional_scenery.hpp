#pragma once

#include <string_view>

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

} // namespace nsim
