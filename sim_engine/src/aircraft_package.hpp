#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace nsim {

struct AircraftParkingGeometry {
    double height_m = 1.38;
    double nose_forward_m = 2.0;
    double main_aft_m = 0.6;
    double main_half_track_m = 1.5;
};

// A directory based aircraft add-on. Paths in aircraft.ini are relative to the
// package unless they start with @shared/, which addresses the game's shared
// asset tree (intended for built-in packages only).
struct AircraftPackage {
    std::string id;
    std::string name;
    std::string manufacturer;
    std::string model;
    std::string registration;
    std::string systems_profile;
    // Optional minimum simulator version declared by the add-on, e.g. "0.3.7".
    std::string min_sim_version;
    std::filesystem::path root;
    std::filesystem::path flight_model_dir;
    std::string exterior_model;
    std::string cockpit_model;
    std::string rain_front;
    std::string rain_side;
    double cockpit_eye_height_m = 0.635;
    double max_flaps_deg = 30.0;
    double max_flap_speed_kt = 122.0;
    AircraftParkingGeometry parking;
    double left_tank_capacity_gal = 26.5;
    double right_tank_capacity_gal = 26.5;
    double oil_capacity_quarts = 8.0;
    double bus_voltage = 28.0;
    bool has_wipers = true;
    bool canopy_continuous = false;
    bool starts_cold_and_dark = false;
    std::unordered_map<std::string, std::string> nodes;
    std::unordered_map<std::string, int> material_classes; // 0=leather, 1=panel, 2=fabric, 3=metal

    bool uses_rotax_912() const { return systems_profile == "rotax_912_uls_v1"; }
};

struct AircraftPackageResult {
    std::vector<AircraftPackage> packages;
    std::vector<std::string> warnings;
};

AircraftPackageResult discover_aircraft_packages(const std::vector<std::filesystem::path> &roots);
bool resolve_aircraft_asset(const AircraftPackage &package, const std::string &asset,
                            const std::filesystem::path &shared_asset_root,
                            std::filesystem::path &resolved, std::string &error);

} // namespace nsim
