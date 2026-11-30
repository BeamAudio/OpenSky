#include "update_checker.hpp"

#include "app_paths.hpp"
#include "opensky_version.hpp"
#include "platform_io.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

namespace nsim {
namespace {

constexpr const char *kReleaseApi = "https://api.github.com/repos/BeamAudio/OpenSky/releases/latest";

// Numeric dot-separated core of a version tag. A leading v/V and any prefix text
// before the first digit are ignored; pre-release ("-...") and build ("+...")
// metadata are not part of the numeric version. Returns at least one component.
std::vector<int> version_numbers(const std::string &tag) {
    std::vector<int> nums;
    const size_t n = tag.size();
    size_t i = 0;
    if (i < n && (tag[i] == 'v' || tag[i] == 'V')) ++i;
    const size_t first_digit = tag.find_first_of("0123456789", i);
    if (first_digit == std::string::npos) { nums.push_back(0); return nums; }
    i = first_digit;
    while (i < n && nums.size() < 4) {
        if (!std::isdigit(static_cast<unsigned char>(tag[i]))) break;
        int value = 0;
        while (i < n && std::isdigit(static_cast<unsigned char>(tag[i]))) {
            value = value * 10 + (tag[i] - '0');
            ++i;
        }
        nums.push_back(value);
        if (i < n && tag[i] == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(tag[i + 1]))) {
            ++i;
        } else {
            break;
        }
    }
    return nums;
}

// Semver pre-release precedence helper: "X.Y.Z-rc1" etc. tag a version that is
// not yet the corresponding full release.
bool has_prerelease(const std::string &tag) {
    const size_t n = tag.size();
    size_t i = 0;
    if (i < n && (tag[i] == 'v' || tag[i] == 'V')) ++i;
    const size_t first_digit = tag.find_first_of("0123456789", i);
    if (first_digit == std::string::npos) return false;
    i = first_digit;
    // Walk the numeric dot-separated core.
    while (i < n) {
        if (!std::isdigit(static_cast<unsigned char>(tag[i]))) break;
        while (i < n && std::isdigit(static_cast<unsigned char>(tag[i]))) ++i;
        if (i < n && tag[i] == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(tag[i + 1]))) {
            ++i;
        } else {
            break;
        }
    }
    return i < n && tag[i] == '-';
}

bool json_read_string(const std::string &json, size_t &pos, std::string &out) {
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '"') return true;
        if (c != '\\') { out.push_back(c); continue; }
        if (pos >= json.size()) return false;
        const char esc = json[pos++];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                // Keep the display readable; full UTF-8 transcoding is unnecessary
                // for a short release-note excerpt.
                pos = std::min(pos + 4, json.size());
                out.push_back('?');
                break;
            }
            default: out.push_back(esc); break;
        }
    }
    return false;
}

bool json_find_string(const std::string &json, const char *key, std::string &out) {
    const std::string needle = std::string("\"") + key + "\"";
    const size_t k = json.find(needle);
    if (k == std::string::npos) return false;
    const size_t colon = json.find(':', k + needle.size());
    if (colon == std::string::npos) return false;
    size_t pos = json.find_first_not_of(" \t\r\n", colon + 1);
    if (pos == std::string::npos) return false;
    return json_read_string(json, pos, out);
}

std::string compact_notes(std::string body) {
    body.erase(std::remove(body.begin(), body.end(), '\r'), body.end());
    size_t first = body.find_first_not_of(" \t\n");
    if (first == std::string::npos) return {};
    body.erase(0, first);
    if (body.size() > 150) {
        body.resize(150);
        const size_t cut = body.find_last_of(" \n");
        if (cut != std::string::npos && cut > 100) body.resize(cut);
        body += "...";
    }
    return body;
}

std::filesystem::path stamp_path() { return opensky_config_dir() / "update_check.txt"; }

bool due_for_check() {
    std::ifstream in(stamp_path());
    long long last = 0;
    if (!(in >> last)) return true;
    const long long now = static_cast<long long>(std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now()));
    return now - last >= 24 * 3600;
}

void record_check() {
    const auto path = stamp_path();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()) << '\n';
    }
    atomic_replace_file(tmp, path);
}

} // namespace

bool version_newer(const std::string &candidate, const std::string &current) {
    const auto a = version_numbers(candidate);
    const auto b = version_numbers(current);
    const size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const int av = i < a.size() ? a[i] : 0;
        const int bv = i < b.size() ? b[i] : 0;
        if (av != bv) return av > bv;
    }
    // Numeric components match: a full release outranks a pre-release of the
    // same version ("0.3.5" > "0.3.5-rc1"), and a pre-release is never newer
    // than the full release. Pre-release vs. pre-release of equal numerics is
    // not "newer".
    const bool a_prerelease = has_prerelease(candidate);
    const bool b_prerelease = has_prerelease(current);
    if (a_prerelease != b_prerelease) return b_prerelease;
    return false;
}

UpdateChecker::~UpdateChecker() {
    if (worker_.joinable()) worker_.join();
}

void UpdateChecker::start() {
    if (worker_.joinable() || finished_.load(std::memory_order_acquire)) return;
    if (!due_for_check()) {
        finished_.store(true, std::memory_order_release);
        return;
    }
    worker_ = std::thread([this]() { run(); });
}

UpdateNotice UpdateChecker::notice() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return notice_;
}

void UpdateChecker::run() {
    UpdateNotice result;
    std::string body;
    const std::string ua = std::string("OpenSky-VFR/") + OPENSKY_VERSION_STRING +
                           " (+https://github.com/BeamAudio/OpenSky)";
    if (http_get_to_string(kReleaseApi, ua.c_str(), 3000, 9000, body)) {
        std::string tag, url, notes;
        if (json_find_string(body, "tag_name", tag) &&
            json_find_string(body, "html_url", url) &&
            version_newer(tag, OPENSKY_VERSION_STRING)) {
            json_find_string(body, "body", notes);
            result.available = true;
            result.version = tag;
            result.url = url;
            result.notes = compact_notes(std::move(notes));
        }
        record_check();
    } else {
        // Keep the stamp clear so a transient network failure retries next start.
        std::fprintf(stderr, "[UPDATE] GitHub release check unavailable; continuing offline\n");
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        notice_ = result;
    }
    finished_.store(true, std::memory_order_release);
}

} // namespace nsim
