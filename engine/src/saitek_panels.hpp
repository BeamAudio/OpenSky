#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nspain {

enum class SaitekPanelKind : uint8_t {
    Unknown = 0,
    SwitchPanel,
    MultiPanel,
    RadioPanel,
    InstrumentPanel,
    BacklitPanel,
};

enum class SaitekEventKind : uint8_t {
    Switch,      // code = SaitekSwitch, press = on/off
    Button,      // code = SaitekButton, press = edge
    Encoder,     // code = SaitekEncoder, delta = +/-1
    Mode,        // code = SaitekMode, press = 1
};

enum SaitekSwitch : int {
    SW_MASTER_BAT = 0, SW_MASTER_ALT, SW_AVIONICS, SW_FUEL_PUMP,
    SW_DE_ICE, SW_PITOT, SW_COWL, SW_PANEL_LIGHT,
    SW_BEACON, SW_NAV_LIGHT, SW_STROBE, SW_TAXI_LIGHT, SW_LANDING_LIGHT,
    SW_MAG_OFF, SW_MAG_RIGHT, SW_MAG_LEFT, SW_MAG_BOTH, SW_STARTER,
    SW_GEAR_UP, SW_GEAR_DOWN, SW_AUTOTHROTTLE,
};

enum SaitekButton : int {
    BTN_AP = 0, BTN_HDG, BTN_NAV, BTN_IAS, BTN_ALT, BTN_VS, BTN_APR, BTN_REV,
    BTN_TOP_ACT_STBY, BTN_BOTTOM_ACT_STBY,
};

enum SaitekEncoder : int {
    ENC_MODE = 0, ENC_TUNE, ENC_TOP_SMALL, ENC_TOP_BIG,
    ENC_BOTTOM_SMALL, ENC_BOTTOM_BIG, ENC_FLAPS, ENC_TRIM,
};

enum SaitekMode : int {
    MODE_ALT = 0, MODE_VS, MODE_IAS, MODE_HDG, MODE_CRS,
    MODE_TOP_COM1, MODE_TOP_COM2, MODE_TOP_NAV1, MODE_TOP_NAV2, MODE_TOP_ADF, MODE_TOP_DME, MODE_TOP_XPDR,
    MODE_BOTTOM_COM1, MODE_BOTTOM_COM2, MODE_BOTTOM_NAV1, MODE_BOTTOM_NAV2,
    MODE_BOTTOM_ADF, MODE_BOTTOM_DME, MODE_BOTTOM_XPDR,
};

struct SaitekEvent {
    SaitekEventKind kind = SaitekEventKind::Switch;
    int code = 0;
    int delta = 0;
    bool press = false;
};

struct SaitekOverlappedState;

struct SaitekPanel {
    std::string path;
    std::string name;
    SaitekPanelKind kind = SaitekPanelKind::Unknown;
    std::array<uint8_t, 4> last{};    // Four data bytes after the HID report-ID byte is stripped
    std::array<uint8_t, 22> feature{}; // display/LED feature report, refreshed as keep-alive
    size_t feature_len = 0;
    bool valid = false;
    int fd = -1;              // Linux hidraw
    void *handle = nullptr;   // Windows HID
    std::array<uint8_t, 8> read_buf{};
    size_t input_len = 0;     // Windows HIDP_CAPS::InputReportByteLength (includes report ID)
    std::shared_ptr<SaitekOverlappedState> io; // Heap-stable OVERLAPPED + I/O buffer on Windows
    bool read_pending = false;
};

size_t saitek_feature_report_len(SaitekPanelKind kind);

// Pure report decoders (shared by the runtime and the headless self-test).
std::vector<SaitekEvent> decode_switch_panel(const std::array<uint8_t, 4> &now,
                                             const std::array<uint8_t, 4> &prev, bool have_prev);
std::vector<SaitekEvent> decode_multi_panel(const std::array<uint8_t, 4> &now,
                                            const std::array<uint8_t, 4> &prev, bool have_prev);
std::vector<SaitekEvent> decode_radio_panel(const std::array<uint8_t, 4> &now,
                                            const std::array<uint8_t, 4> &prev, bool have_prev);

class SaitekPanels {
public:
    SaitekPanels() = default;
    ~SaitekPanels();
    SaitekPanels(const SaitekPanels &) = delete;
    SaitekPanels &operator=(const SaitekPanels &) = delete;

    void rescan();
    void poll(std::vector<SaitekEvent> &out);
    void set_multi_display(int mode, int alt_ft, int vs_fpm,
                           int ias_kt, int hdg_deg, int crs_deg, uint8_t annunciators);
    const std::vector<SaitekPanel> &panels() const { return panels_; }
    static bool run_selftest();
    void shutdown();

private:
    void close_all();
    void refresh_feature(SaitekPanel &p);
    std::vector<SaitekPanel> panels_;
    std::chrono::steady_clock::time_point last_refresh_{};
};

} // namespace nspain
