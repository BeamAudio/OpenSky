#include "weather_dynamics.hpp"

#include <algorithm>
#include <cmath>

namespace nsim {
namespace {

constexpr float clampf(float v, float lo, float hi) { return std::clamp(v, lo, hi); }
float smoothf(float lo, float hi, float x) {
    const float u = clampf((x - lo) / (hi - lo), 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

} // namespace

WeatherSnapshot make_dynamic_synoptic(int season, float slot, int regime, float severity,
                                      double lat_deg, double alt_m) {
    const int s = std::clamp(season, 0, 3);
    const int r = std::clamp(regime, 0, 5);
    const float sev = clampf(severity, 0.0f, 1.0f);
    // Day strength from the 10 baked-equivalent solar phases; night uses the extra slot.
    const float phase = (slot >= 0.0f && slot <= 9.0f) ? (slot + 0.5f) / 10.0f : 0.0f;
    const float day = std::sin(phase * 3.14159265f);
    const float lat_factor = static_cast<float>(std::clamp(std::abs(lat_deg) / 60.0, 0.0, 1.2));
    const float alt_km = static_cast<float>(std::max(0.0, alt_m)) / 1000.0f;

    WeatherSnapshot out;
    out.season = s;
    out.slot = static_cast<int>(slot);
    // WindRegime has 6 entries incl. WINTER_ICING (5); baked .nswx only defines
    // NSWX_TYPES (5) weather types 0..4. Keep WeatherSnapshot::wtype inside the
    // pack range. `wtype` is currently not read downstream; regime stays `r`.
    out.wtype = std::min(r, nspain::NSWX_TYPES - 1);

    // Seasonal mean temperature with a realistic diurnal swing and altitude lapse.
    static constexpr float kMeanC[4] = {3.0f, 12.0f, 24.0f, 14.0f};
    out.oat_sl_c = kMeanC[s] - 7.0f * lat_factor + 7.5f * day - 6.0f * sev;
    out.dewpoint_sl_c = out.oat_sl_c - (9.0f - 5.0f * sev - 1.5f * day);

    // Convective cloud amount peaks in the afternoon; winter and storm regimes are wetter.
    static constexpr float kBaseCov[4] = {0.62f, 0.48f, 0.40f, 0.52f};
    float cov = kBaseCov[s] + 0.32f * sev + 0.10f * smoothf(0.45f, 0.85f, phase);
    if (r == 0) cov += 0.08f * day;                       // anabatic cumulus
    if (r == 2) cov += 0.18f;                             // crest crossing
    if (r == 3) cov += 0.12f * (1.0f - day);              // valley fog
    if (r == 4) cov = std::max(cov, 0.82f);               // storms
    if (r == 5) cov = std::max(cov, 0.70f);               // icing front
    out.cloud_cov = clampf(cov, 0.04f, 0.99f);

    out.cloud_base_m = clampf(2100.0f + 1400.0f * (1.0f - sev) + 350.0f * s
                              - (r == 3 ? 1400.0f : 0.0f) - (r == 4 ? 700.0f : 0.0f)
                              - (r == 5 ? 900.0f : 0.0f), 420.0f, 5200.0f);
    out.cloud_thick_m = clampf(1300.0f + 1900.0f * sev + (r == 4 ? 1500.0f : 0.0f), 500.0f, 5200.0f);

    out.precip = clampf((sev - 0.35f) * 1.6f + (r == 4 ? 0.55f : 0.0f) + (r == 5 ? 0.35f : 0.0f), 0.0f, 1.0f);
    out.precip_mm_hr = out.precip * (r == 4 ? 34.0f : 14.0f);
    out.storm_int = clampf((r == 4 ? 0.75f : 0.0f) + 0.5f * sev, 0.0f, 1.0f);
    out.turb_scale = clampf(0.20f + 0.42f * sev + (r == 0 ? 0.22f * day : 0.0f) +
                            (r == 4 ? 0.30f : 0.0f), 0.05f, 1.0f);

    static constexpr float kWindDir[6] = {215.0f, 310.0f, 185.0f, 70.0f, 245.0f, 330.0f};
    out.wind_dir_from_deg = std::fmod(kWindDir[r] + 12.0f * sev + 360.0f, 360.0f);
    out.wind_speed_10m_mps = clampf(3.2f + 7.0f * sev + (r == 1 ? 5.0f : 0.0f) +
                                    (r == 4 ? 4.0f : 0.0f) + 2.0f * day, 0.5f, 26.0f);
    out.qnh_hpa = clampf(1015.0f - 9.0f * sev - alt_km * 1.5f, 970.0f, 1035.0f);
    out.haze_mult = clampf(0.9f + 0.5f * (1.0f - out.cloud_cov) + (r == 3 ? 0.8f : 0.0f), 0.7f, 2.6f);
    out.visibility_m = clampf(42000.0f - 33000.0f * sev - (r == 3 ? 30000.0f : 0.0f), 900.0f, 60000.0f);
    out.wave_amp = clampf(0.10f + 0.45f * sev + (r == 4 ? 0.25f : 0.0f), 0.0f, 1.0f);

    // Seasonal snowline is part of the climate itself, not a rendering-only scalar.
    static constexpr float kSnowline[4] = {2150.0f, 2550.0f, 3250.0f, 2450.0f};
    out.snowline_m = clampf(kSnowline[s] + 95.0f * (out.oat_sl_c - 10.0f), 1200.0f, 4200.0f);

    // r == WindRegime::WINTER_ICING (5): no baked type name; don't mislabel as
    // CONVECTIVE STORM. NSWX_TYPES (5) caps baked types 0..4.
    const std::string wtype_label = (r == nspain::NSWX_TYPES)
        ? std::string("WINTER ICING")
        : std::string(WeatherLibrary::type_name(std::min(r, nspain::NSWX_TYPES - 1)));
    out.label = "DYNAMIC " + std::string(WeatherLibrary::season_name(s)) + " / " + wtype_label;
    out.summary = "Analytic climate forced by season, solar phase and selected regime; evolved by the live solver.";
    return out;
}

void make_dynamic_climate_field(const std::vector<float> &slope_e, const std::vector<float> &slope_n,
                                const WeatherSnapshot &synoptic, std::vector<float> &out) {
    out.resize(slope_e.size() * 4);
    const float dir = synoptic.wind_dir_from_deg * 3.14159265f / 180.0f;
    const float u = -std::sin(dir) * synoptic.wind_speed_10m_mps;
    const float v = -std::cos(dir) * synoptic.wind_speed_10m_mps;
    const float spread = std::max(0.0f, synoptic.oat_sl_c - synoptic.dewpoint_sl_c);
    const float moisture = 1.0f - smoothf(2.0f, 16.0f, spread);
    for (size_t i = 0; i < slope_e.size(); ++i) {
        const float lift = std::clamp(u * slope_e[i] + v * slope_n[i], -4.0f, 4.0f);
        out[i * 4] = u;
        out[i * 4 + 1] = v;
        out[i * 4 + 2] = lift;
        out[i * 4 + 3] = clampf(synoptic.cloud_cov + lift / (1.0f + std::abs(lift)) *
                                  (0.16f + 0.32f * moisture), 0.0f, 1.0f);
    }
}

} // namespace nsim
