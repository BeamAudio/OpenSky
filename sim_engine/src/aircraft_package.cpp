#include "aircraft_package.hpp"

#include "opensky_version.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_set>

namespace nsim {
namespace {

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool contained_by(const std::filesystem::path &root, const std::filesystem::path &path) {
    auto r = root.begin();
    auto p = path.begin();
    for (; r != root.end(); ++r, ++p) if (p == path.end() || *r != *p) return false;
    return true;
}

bool valid_id(const std::string &id) {
    if (id.empty() || id.size() > 48) return false;
    return std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

bool parse_number(const std::string &text, double &out) {
    try {
        size_t used = 0;
        out = std::stod(text, &used);
        return used == text.size() && std::isfinite(out);
    } catch (...) { return false; }
}

bool parse_bool(const std::string &text, bool &out) {
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") { out = true; return true; }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") { out = false; return true; }
    return false;
}

// Numeric dot-separated version components, ignoring any pre-release suffix.
std::vector<int> version_components(const std::string &value) {
    std::vector<int> parts;
    size_t i = 0;
    while (i < value.size() && parts.size() < 4) {
        while (i < value.size() && !std::isdigit(static_cast<unsigned char>(value[i]))) ++i;
        if (i >= value.size()) break;
        int number = 0;
        while (i < value.size() && std::isdigit(static_cast<unsigned char>(value[i])))
            number = number * 10 + (value[i++] - '0');
        parts.push_back(number);
        if (i < value.size() && value[i] == '.') ++i; else break;
    }
    if (parts.empty()) parts.push_back(0);
    return parts;
}

bool valid_version_text(const std::string &value) {
    bool digit = false;
    for (const char ch : value) {
        if (std::isdigit(static_cast<unsigned char>(ch))) digit = true;
        else if (ch != '.' && ch != '-' && ch != '+') return false;
    }
    return digit;
}

bool version_less(const std::vector<int> &a, const std::vector<int> &b) {
    const size_t count = std::max(a.size(), b.size());
    for (size_t i = 0; i < count; ++i) {
        const int av = i < a.size() ? a[i] : 0;
        const int bv = i < b.size() ? b[i] : 0;
        if (av != bv) return av < bv;
    }
    return false;
}

bool valid_package_asset(const std::filesystem::path &root, const std::string &value,
                         bool required, std::string &error) {
    if (value.empty() || value == "-") {
        if (required) error = "required asset path is empty";
        return !required;
    }
    if (value.rfind("@shared/", 0) == 0) {
        const std::filesystem::path rel(value.substr(8));
        if (rel.empty() || rel.is_absolute()) { error = "invalid shared asset path"; return false; }
        for (const auto &part : rel) if (part == "..") { error = "shared asset path escapes its root"; return false; }
        return true;
    }
    const std::filesystem::path rel(value);
    if (rel.is_absolute()) { error = "package asset paths must be relative"; return false; }
    for (const auto &part : rel) if (part == "..") { error = "package asset path escapes its root"; return false; }
    std::error_code ec;
    const auto full = std::filesystem::weakly_canonical(root / rel, ec);
    if (ec || !contained_by(root, full) || !std::filesystem::is_regular_file(full, ec) || ec) {
        error = "package asset is missing or resolves outside the package";
        return false;
    }
    return true;
}

bool load_one(const std::filesystem::path &directory, AircraftPackage &out, std::string &error) {
    std::error_code ec;
    const auto root = std::filesystem::canonical(directory, ec);
    if (ec || !std::filesystem::is_directory(root)) { error = "package directory is unavailable"; return false; }
    const auto manifest = root / "aircraft.ini";
    std::ifstream in(manifest);
    if (!in) { error = "missing aircraft.ini"; return false; }

    std::unordered_map<std::string, std::string> values;
    std::string line;
    size_t line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) { error = "expected key=value at line " + std::to_string(line_no); return false; }
        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        if (key.empty() || value.empty()) { error = "empty key or value at line " + std::to_string(line_no); return false; }
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
        if (!values.emplace(std::move(key), std::move(value)).second) {
            error = "duplicate key at line " + std::to_string(line_no); return false;
        }
    }

    static const std::unordered_set<std::string> fixed_keys = {
        "format", "version", "id", "name", "manufacturer", "model", "registration", "systems_profile",
        "flight_model_dir", "exterior_model", "cockpit_model", "rain_front", "rain_side",
        "cockpit_eye_height_m", "max_flaps_deg", "left_tank_capacity_gal",
        "right_tank_capacity_gal", "oil_capacity_quarts", "bus_voltage", "min_sim_version"
    };
    static const std::unordered_set<std::string> format_2_keys = {
        "max_flap_speed_kt", "parking_height_m", "nose_gear_forward_m", "main_gear_aft_m", "main_gear_half_track_m",
        "has_wipers", "canopy_continuous", "starts_cold_and_dark"
    };
    const auto version = values.find("version");
    const bool version_2 = version != values.end() && version->second == "2";
    for (const auto &[key, _] : values) if (!fixed_keys.contains(key) &&
        !(version_2 && format_2_keys.contains(key)) &&
        key.rfind("node.", 0) != 0 &&
        !(version_2 && key.rfind("material.", 0) == 0)) {
        error = "unsupported manifest key '" + key + "'"; return false;
    }
    auto get = [&](const char *key) -> std::string {
        const auto it = values.find(key);
        return it == values.end() ? std::string{} : it->second;
    };
    if (get("format") != "opensky-aircraft" || (get("version") != "1" && !version_2)) {
        error = "format must be opensky-aircraft version 1 or 2"; return false;
    }
    out.id = get("id");
    out.name = get("name");
    out.manufacturer = get("manufacturer");
    out.model = get("model");
    out.registration = get("registration");
    out.systems_profile = get("systems_profile");
    out.min_sim_version = get("min_sim_version");
    if (!out.min_sim_version.empty() &&
        (out.min_sim_version.size() > 24 || !valid_version_text(out.min_sim_version))) {
        error = "min_sim_version must be a numeric version such as 0.3.7"; return false;
    }
    if (!valid_id(out.id) || out.name.empty() || out.name.size() > 100 || out.manufacturer.size() > 100 ||
        out.model.size() > 100 || out.registration.size() > 24) { error = "invalid id or display metadata"; return false; }
    if (out.systems_profile == "c172s") out.systems_profile = "single_piston_v1";
    if (out.systems_profile != "single_piston_v1" && !(version_2 && out.uses_rotax_912())) {
        error = "unsupported systems_profile for this manifest version"; return false;
    }
    if (out.uses_rotax_912()) {
        out.bus_voltage = 14.0;
        out.has_wipers = false;
        out.canopy_continuous = true;
        out.starts_cold_and_dark = true;
        for (const char *key : {"left_tank_capacity_gal", "right_tank_capacity_gal", "oil_capacity_quarts",
                                "max_flaps_deg", "max_flap_speed_kt", "parking_height_m",
                                "nose_gear_forward_m", "main_gear_aft_m", "main_gear_half_track_m"}) {
            if (!values.contains(key)) {
                error = std::string("rotax_912_uls_v1 requires ") + key; return false;
            }
        }
    }
    if (version_2) {
        auto opt_bool = [&](const char *key, bool &target) {
            const auto text = get(key);
            if (text.empty()) return true;
            if (!parse_bool(text, target)) {
                error = std::string(key) + " must be true/false or 1/0";
                return false;
            }
            return true;
        };
        if (!opt_bool("has_wipers", out.has_wipers) ||
            !opt_bool("canopy_continuous", out.canopy_continuous) ||
            !opt_bool("starts_cold_and_dark", out.starts_cold_and_dark)) return false;
    }
    out.root = root;
    const std::string model_dir = get("flight_model_dir");
    if (model_dir.empty() || model_dir == "-") { error = "flight_model_dir is required"; return false; }
    const auto rel_dir = std::filesystem::path(model_dir);
    if (rel_dir.is_absolute()) { error = "flight_model_dir must be relative"; return false; }
    for (const auto &part : rel_dir) if (part == "..") { error = "flight_model_dir escapes package root"; return false; }
    out.flight_model_dir = std::filesystem::canonical(root / rel_dir, ec);
    if (ec || !contained_by(root, out.flight_model_dir) || !std::filesystem::is_directory(out.flight_model_dir)) {
        error = "flight_model_dir is missing or outside package"; return false;
    }
    if (!std::filesystem::is_regular_file(out.flight_model_dir / (out.flight_model_dir.filename().string() + ".xml"), ec) || ec) {
        error = "flight_model_dir must contain a JSBSim file named after its directory"; return false;
    }
    out.exterior_model = get("exterior_model");
    out.cockpit_model = get("cockpit_model");
    out.rain_front = get("rain_front");
    out.rain_side = get("rain_side");
    for (const auto &[path, required] : {std::pair{&out.exterior_model, true},
                                         std::pair{&out.cockpit_model, true},
                                         std::pair{&out.rain_front, false},
                                         std::pair{&out.rain_side, false}}) {
        if (!valid_package_asset(root, *path, required, error)) return false;
        if (*path == "-") path->clear();
    }
    double numeric = 0.0;
    if (const auto eye = get("cockpit_eye_height_m"); !eye.empty()) {
        if (!parse_number(eye, numeric) || numeric < 0.0 || numeric > 5.0) { error = "cockpit_eye_height_m must be between 0 and 5"; return false; }
        out.cockpit_eye_height_m = numeric;
    }
    auto optional_number = [&](const char *key, double minimum, double maximum, double &target) {
        const auto text = get(key);
        if (text.empty()) return true;
        if (!parse_number(text, numeric) || numeric < minimum || numeric > maximum) {
            error = std::string(key) + " is outside its supported range";
            return false;
        }
        target = numeric;
        return true;
    };
    if (!optional_number("max_flaps_deg", 1.0, 60.0, out.max_flaps_deg) ||
        !optional_number("left_tank_capacity_gal", 1.0, 150.0, out.left_tank_capacity_gal) ||
        !optional_number("right_tank_capacity_gal", 1.0, 150.0, out.right_tank_capacity_gal) ||
        !optional_number("oil_capacity_quarts", 1.0, 40.0, out.oil_capacity_quarts) ||
        !optional_number("max_flap_speed_kt", 20.0, 250.0, out.max_flap_speed_kt) ||
        !optional_number("parking_height_m", 0.15, 5.0, out.parking.height_m) ||
        !optional_number("nose_gear_forward_m", 0.1, 10.0, out.parking.nose_forward_m) ||
        !optional_number("main_gear_aft_m", 0.0, 10.0, out.parking.main_aft_m) ||
        !optional_number("main_gear_half_track_m", 0.1, 10.0, out.parking.main_half_track_m)) return false;
    if (const auto volts = get("bus_voltage"); !volts.empty()) {
        if (!parse_number(volts, numeric) || (std::abs(numeric - 14.0) > 0.01 && std::abs(numeric - 28.0) > 0.01)) {
            error = "bus_voltage must be 14 or 28"; return false;
        }
        if (out.uses_rotax_912() && std::abs(numeric - 14.0) > 0.01) {
            error = "rotax_912_uls_v1 requires a 14 V charging bus"; return false;
        }
        out.bus_voltage = numeric;
    }
    for (const auto &[key, value] : values) if (key.rfind("node.", 0) == 0) {
        const std::string role = key.substr(5);
        if (role.empty() || role.size() > 48 || value.empty() || value.size() > 100 ||
            !std::all_of(role.begin(), role.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; })) {
            error = "invalid visual node mapping"; return false;
        }
        out.nodes.emplace(key.substr(5), value);
    } else if (version_2 && key.rfind("material.", 0) == 0) {
        const std::string mat_name = key.substr(9);
        std::string lower = value;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        int cls = -1;
        if (lower == "leather" || lower == "0") cls = 0;
        else if (lower == "panel" || lower == "1") cls = 1;
        else if (lower == "fabric" || lower == "abs" || lower == "2") cls = 2;
        else if (lower == "metal" || lower == "3") cls = 3;
        if (mat_name.empty() || mat_name.size() > 100 || cls < 0) {
            error = "invalid material class mapping (expected leather, panel, fabric, or metal)";
            return false;
        }
        out.material_classes.emplace(mat_name, cls);
    }
    return true;
}

} // namespace

AircraftPackageResult discover_aircraft_packages(const std::vector<std::filesystem::path> &roots) {
    AircraftPackageResult result;
    std::set<std::string> ids;
    for (const auto &root : roots) {
        std::error_code ec;
        if (!std::filesystem::is_directory(root, ec)) continue;
        for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec) || ec) { ec.clear(); continue; }
            if (!std::filesystem::exists(it->path() / "aircraft.ini", ec)) { ec.clear(); continue; }
            AircraftPackage package;
            std::string error;
            if (!load_one(it->path(), package, error)) {
                result.warnings.push_back(it->path().string() + ": " + error);
                continue;
            }
            std::string folded_id = package.id;
        std::transform(folded_id.begin(), folded_id.end(), folded_id.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (!ids.insert(folded_id).second) {
                result.warnings.push_back(it->path().string() + ": duplicate aircraft id '" + package.id + "' (earlier package wins)");
                continue;
            }
            // Add-ons are released independently of the simulator. Refuse a
            // package that declares a newer minimum version than this build so
            // an older simulator cannot load incompatible content.
            if (!package.min_sim_version.empty() &&
                version_less(version_components(OPENSKY_VERSION_STRING),
                             version_components(package.min_sim_version))) {
                result.warnings.push_back(it->path().string() + ": requires OpenSky " +
                    package.min_sim_version + " or newer (this build is " + OPENSKY_VERSION_STRING + ")");
                continue;
            }
            result.packages.push_back(std::move(package));
        }
        if (ec) result.warnings.push_back(root.string() + ": could not finish scanning aircraft packages");
    }
    return result;
}

bool resolve_aircraft_asset(const AircraftPackage &package, const std::string &asset,
                            const std::filesystem::path &shared_asset_root,
                            std::filesystem::path &resolved, std::string &error) {
    if (asset.empty()) { resolved.clear(); return true; }
    const bool shared = asset.rfind("@shared/", 0) == 0;
    const auto base = shared ? shared_asset_root : package.root;
    const auto value = shared ? asset.substr(8) : asset;
    const auto rel = std::filesystem::path(value);
    if (rel.empty() || rel.is_absolute()) { error = "invalid aircraft asset path"; return false; }
    for (const auto &part : rel) if (part == "..") { error = "aircraft asset path escapes its package"; return false; }
    std::error_code ec;
    const auto canonical_base = std::filesystem::canonical(base, ec);
    if (ec) { error = "asset root is unavailable"; return false; }
    resolved = std::filesystem::canonical(canonical_base / rel, ec);
    if (ec || !contained_by(canonical_base, resolved) || !std::filesystem::is_regular_file(resolved, ec) || ec) {
        error = "aircraft asset is missing or outside its allowed root";
        return false;
    }
    return true;
}

} // namespace nsim
