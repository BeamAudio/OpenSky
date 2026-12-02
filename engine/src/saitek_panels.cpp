#include "saitek_panels.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace nspain {
namespace {

SaitekPanelKind classify_panel(const std::string &name) {
    std::string low;
    low.reserve(name.size());
    for (char c : name) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    auto has = [&](const char *s) { return low.find(s) != std::string::npos; };
    if (has("switch panel")) return SaitekPanelKind::SwitchPanel;
    if (has("multi panel")) return SaitekPanelKind::MultiPanel;
    if (has("radio panel")) return SaitekPanelKind::RadioPanel;
    if (has("instrument panel")) return SaitekPanelKind::InstrumentPanel;
    if (has("backlit") || has("information panel")) return SaitekPanelKind::BacklitPanel;
    return SaitekPanelKind::Unknown;
}

void edge(std::vector<SaitekEvent> &out, bool now, bool was, SaitekEventKind kind, int code) {
    if (now && !was) out.push_back({kind, code, 0, true});
}

} // namespace

struct SaitekOverlappedState {
#ifdef _WIN32
    OVERLAPPED ol{};
    HANDLE event = nullptr;
    std::array<uint8_t, 8> read_buf{};
#endif
};

size_t saitek_feature_report_len(SaitekPanelKind kind) {
    switch (kind) {
        case SaitekPanelKind::MultiPanel:  return 13;
        case SaitekPanelKind::SwitchPanel: return 2;
        case SaitekPanelKind::RadioPanel:  return 22;
        default: return 0;
    }
}

std::vector<SaitekEvent> decode_switch_panel(const std::array<uint8_t, 4> &now4,
                                             const std::array<uint8_t, 4> &prev4, bool have_prev) {
    const std::array<uint8_t, 3> now{now4[0], now4[1], now4[2]};
    const std::array<uint8_t, 3> prev{prev4[0], prev4[1], prev4[2]};
    std::vector<SaitekEvent> out;
    struct Bit { int byte, bit, code; };
    static constexpr Bit kBits[] = {
        {0, 0, SW_MASTER_BAT}, {0, 1, SW_MASTER_ALT}, {0, 2, SW_AVIONICS}, {0, 3, SW_FUEL_PUMP},
        {0, 4, SW_DE_ICE}, {0, 5, SW_PITOT}, {0, 6, SW_COWL}, {0, 7, SW_PANEL_LIGHT},
        {1, 0, SW_BEACON}, {1, 1, SW_NAV_LIGHT}, {1, 2, SW_STROBE}, {1, 3, SW_TAXI_LIGHT},
        {1, 4, SW_LANDING_LIGHT},
        {1, 5, SW_MAG_OFF}, {1, 6, SW_MAG_RIGHT}, {1, 7, SW_MAG_LEFT},
        {2, 0, SW_MAG_BOTH}, {2, 1, SW_STARTER}, {2, 2, SW_GEAR_UP}, {2, 3, SW_GEAR_DOWN},
    };
    if (!have_prev) {
        const bool taxi_on = (now[1] & (1u << 3)) != 0;
        const bool land_on = (now[1] & (1u << 4)) != 0;
        for (const auto &b : kBits) {
            const bool n = (now[b.byte] & (1u << b.bit)) != 0;
            if ((b.code >= SW_MAG_OFF && b.code <= SW_MAG_BOTH) || b.code == SW_STARTER) {
                if (n) out.push_back({SaitekEventKind::Switch, b.code, 0, true});
                continue;
            }
            if ((b.code == SW_TAXI_LIGHT || b.code == SW_LANDING_LIGHT) && !n && (taxi_on || land_on))
                continue;
            out.push_back({SaitekEventKind::Switch, b.code, 0, n});
        }
        return out;
    }
    for (const auto &b : kBits) {
        const bool n = (now[b.byte] & (1u << b.bit)) != 0;
        const bool p = (prev[b.byte] & (1u << b.bit)) != 0;
        if (n != p) out.push_back({SaitekEventKind::Switch, b.code, 0, n});
    }
    return out;
}

std::vector<SaitekEvent> decode_multi_panel(const std::array<uint8_t, 4> &now4,
                                            const std::array<uint8_t, 4> &prev4, bool have_prev) {
    const std::array<uint8_t, 3> now{now4[0], now4[1], now4[2]};
    const std::array<uint8_t, 3> prev{prev4[0], prev4[1], prev4[2]};
    std::vector<SaitekEvent> out;
    struct Bit { int byte, bit, code; SaitekEventKind kind; int delta; };
    static constexpr Bit kBits[] = {
        {0, 0, MODE_ALT, SaitekEventKind::Mode, 0}, {0, 1, MODE_VS, SaitekEventKind::Mode, 0},
        {0, 2, MODE_IAS, SaitekEventKind::Mode, 0}, {0, 3, MODE_HDG, SaitekEventKind::Mode, 0},
        {0, 4, MODE_CRS, SaitekEventKind::Mode, 0},
        {0, 5, ENC_TUNE, SaitekEventKind::Encoder, +1}, // tune clockwise
        {0, 6, ENC_TUNE, SaitekEventKind::Encoder, -1}, // tune counter-clockwise
        {0, 7, BTN_AP, SaitekEventKind::Button, 0},
        {1, 0, BTN_HDG, SaitekEventKind::Button, 0}, {1, 1, BTN_NAV, SaitekEventKind::Button, 0},
        {1, 2, BTN_IAS, SaitekEventKind::Button, 0}, {1, 3, BTN_ALT, SaitekEventKind::Button, 0},
        {1, 4, BTN_VS, SaitekEventKind::Button, 0}, {1, 5, BTN_APR, SaitekEventKind::Button, 0},
        {1, 6, BTN_REV, SaitekEventKind::Button, 0}, {1, 7, SW_AUTOTHROTTLE, SaitekEventKind::Switch, 0},
        // Flap lever: bit 16 = UP, bit 17 = DOWN. At the consumer +delta means
        // "more flaps", so the up detent must subtract and the down detent add.
        {2, 0, ENC_FLAPS, SaitekEventKind::Encoder, -1}, // flaps up
        {2, 1, ENC_FLAPS, SaitekEventKind::Encoder, +1}, // flaps down
        {2, 2, ENC_TRIM, SaitekEventKind::Encoder, -1}, {2, 3, ENC_TRIM, SaitekEventKind::Encoder, +1},
    };
    if (!have_prev) {
        for (const auto &b : kBits) {
            const bool n = (now[b.byte] & (1u << b.bit)) != 0;
            if (b.kind == SaitekEventKind::Mode && n)
                out.push_back({b.kind, b.code, 0, true});
            else if (b.kind == SaitekEventKind::Switch)
                out.push_back({b.kind, b.code, 0, n});
        }
        return out;
    }
    for (const auto &b : kBits) {
        const bool n = (now[b.byte] & (1u << b.bit)) != 0;
        const bool p = (prev[b.byte] & (1u << b.bit)) != 0;
        if (b.kind == SaitekEventKind::Encoder) {
            if (n && !p) out.push_back({b.kind, b.code, b.delta, true});
        } else if (b.kind == SaitekEventKind::Switch) {
            if (n != p) out.push_back({b.kind, b.code, 0, n});
        } else {
            edge(out, n, p, b.kind, b.code);
        }
    }
    return out;
}

std::vector<SaitekEvent> decode_radio_panel(const std::array<uint8_t, 4> &now4,
                                            const std::array<uint8_t, 4> &prev4, bool have_prev) {
    const std::array<uint8_t, 3> now{now4[0], now4[1], now4[2]};
    const std::array<uint8_t, 3> prev{prev4[0], prev4[1], prev4[2]};
    std::vector<SaitekEvent> out;
    struct Bit { int byte, bit, code; SaitekEventKind kind; int delta; };
    static constexpr Bit kBits[] = {
        {0, 0, MODE_TOP_COM1, SaitekEventKind::Mode, 0},
        {0, 1, MODE_TOP_COM2, SaitekEventKind::Mode, 0},
        {0, 2, MODE_TOP_NAV1, SaitekEventKind::Mode, 0},
        {0, 3, MODE_TOP_NAV2, SaitekEventKind::Mode, 0},
        {0, 4, MODE_TOP_ADF, SaitekEventKind::Mode, 0},
        {0, 5, MODE_TOP_DME, SaitekEventKind::Mode, 0},
        {0, 6, MODE_TOP_XPDR, SaitekEventKind::Mode, 0},
        {0, 7, MODE_BOTTOM_COM1, SaitekEventKind::Mode, 0},
        {1, 0, MODE_BOTTOM_COM2, SaitekEventKind::Mode, 0},
        {1, 1, MODE_BOTTOM_NAV1, SaitekEventKind::Mode, 0},
        {1, 2, MODE_BOTTOM_NAV2, SaitekEventKind::Mode, 0},
        {1, 3, MODE_BOTTOM_ADF, SaitekEventKind::Mode, 0},
        {1, 4, MODE_BOTTOM_DME, SaitekEventKind::Mode, 0},
        {1, 5, MODE_BOTTOM_XPDR, SaitekEventKind::Mode, 0},
        {1, 6, BTN_TOP_ACT_STBY, SaitekEventKind::Button, 0},
        {1, 7, BTN_BOTTOM_ACT_STBY, SaitekEventKind::Button, 0},
        {2, 0, ENC_TOP_SMALL, SaitekEventKind::Encoder, +1},
        {2, 1, ENC_TOP_SMALL, SaitekEventKind::Encoder, -1},
        {2, 2, ENC_TOP_BIG, SaitekEventKind::Encoder, +1},
        {2, 3, ENC_TOP_BIG, SaitekEventKind::Encoder, -1},
        {2, 4, ENC_BOTTOM_SMALL, SaitekEventKind::Encoder, +1},
        {2, 5, ENC_BOTTOM_SMALL, SaitekEventKind::Encoder, -1},
        {2, 6, ENC_BOTTOM_BIG, SaitekEventKind::Encoder, +1},
        {2, 7, ENC_BOTTOM_BIG, SaitekEventKind::Encoder, -1},
    };
    if (!have_prev) {
        for (const auto &b : kBits) {
            if (b.kind == SaitekEventKind::Mode && (now[b.byte] & (1u << b.bit)) != 0)
                out.push_back({b.kind, b.code, 0, true});
        }
        return out;
    }
    for (const auto &b : kBits) {
        const bool n = (now[b.byte] & (1u << b.bit)) != 0;
        const bool p = (prev[b.byte] & (1u << b.bit)) != 0;
        if (b.kind == SaitekEventKind::Encoder) {
            if (n && !p) out.push_back({b.kind, b.code, b.delta, true});
        } else {
            edge(out, n, p, b.kind, b.code);
        }
    }
    return out;
}

void SaitekPanels::close_all() {
    for (auto &p : panels_) {
#ifdef _WIN32
        if (p.handle) {
            HANDLE h = static_cast<HANDLE>(p.handle);
            if (p.read_pending && p.io) {
                CancelIoEx(h, &p.io->ol);
                DWORD bytes = 0;
                if (!GetOverlappedResult(h, &p.io->ol, &bytes, FALSE) && p.io->event)
                    WaitForSingleObject(p.io->event, 200);
                p.read_pending = false;
            }
            if (p.io && p.io->event) {
                CloseHandle(p.io->event);
                p.io->event = nullptr;
            }
            p.io.reset();
            CloseHandle(h);
            p.handle = nullptr;
        }
#else
        if (p.fd >= 0) { ::close(p.fd); p.fd = -1; }
#endif
    }
    panels_.clear();
}

SaitekPanels::~SaitekPanels() { shutdown(); }

void SaitekPanels::shutdown() { close_all(); }

void SaitekPanels::rescan() {
    close_all();
#ifdef _WIN32
    // HID device interface enumeration. Panel report data is read with ReadFile
    // on the returned handle; only the three known panel types are accepted.
    GUID guid{};
    HidD_GetHidGuid(&guid);
    HDEVINFO info = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return;
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof(iface);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(info, nullptr, &guid, i, &iface); ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(info, &iface, nullptr, 0, &needed, nullptr);
        if (needed == 0) continue;
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(
            std::malloc(needed));
        if (!detail) continue;
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof(dev);
        if (!SetupDiGetDeviceInterfaceDetailW(info, &iface, detail, needed, nullptr, &dev)) {
            std::free(detail);
            continue;
        }
        HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            HIDD_ATTRIBUTES attr{};
            attr.Size = sizeof(attr);
            if (HidD_GetAttributes(h, &attr)) {
                wchar_t product[128]{};
                HidD_GetProductString(h, product, sizeof(product));
                std::string name;
                int n = WideCharToMultiByte(CP_UTF8, 0, product, -1, nullptr, 0, nullptr, nullptr);
                if (n > 1) {
                    name.resize(static_cast<size_t>(n - 1));
                    WideCharToMultiByte(CP_UTF8, 0, product, -1, name.data(), n, nullptr, nullptr);
                }
                const auto kind = classify_panel(name);
                if (kind != SaitekPanelKind::Unknown) {
                    SaitekPanel p;
                    p.name = name;
                    p.kind = kind;
                    p.handle = h;
                    // HidD_GetInputReport is not supported by these panels; input
                    // must come from an overlapped interrupt-pipe ReadFile. Query
                    // the exact report length from the HID caps and keep the event
                    // and buffer alive between polls.
                    PHIDP_PREPARSED_DATA prep = nullptr;
                    if (HidD_GetPreparsedData(h, &prep)) {
                        HIDP_CAPS caps{};
                        if (HidP_GetCaps(prep, &caps) == HIDP_STATUS_SUCCESS)
                            p.input_len = caps.InputReportByteLength;
                        HidD_FreePreparsedData(prep);
                    }
                    if (p.input_len == 0 || p.input_len > p.read_buf.size()) p.input_len = 4;
                    p.io = std::make_shared<SaitekOverlappedState>();
                    p.io->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    panels_.push_back(std::move(p));
                    std::printf("[SAITEK] Connected %s (kind=%d)\n", panels_.back().name.c_str(),
                                static_cast<int>(panels_.back().kind));
                    h = INVALID_HANDLE_VALUE;
                }
            }
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        std::free(detail);
    }
    SetupDiDestroyDeviceInfoList(info);
#else
    DIR *dir = opendir("/dev");
    if (!dir) return;
    while (dirent *ent = readdir(dir)) {
        if (std::strncmp(ent->d_name, "hidraw", 6) != 0) continue;
        const std::string path = std::string("/dev/") + ent->d_name;
        int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        char buf[256]{};
        std::string name;
        // hidraw does not expose a product string through sysfs path alone; read
        // the device uevent for HID_NAME.
        const std::string uevent = std::string("/sys/class/hidraw/") + ent->d_name + "/device/uevent";
        FILE *f = fopen(uevent.c_str(), "r");
        if (f) {
            while (fgets(buf, sizeof(buf), f)) {
                if (std::strncmp(buf, "HID_NAME=", 9) == 0) {
                    name = buf + 9;
                    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) name.pop_back();
                    break;
                }
            }
            fclose(f);
        }
        const auto kind = classify_panel(name);
        if (kind != SaitekPanelKind::Unknown) {
            SaitekPanel p;
            p.path = path;
            p.name = name.empty() ? path : name;
            p.kind = kind;
            p.fd = fd;
            panels_.push_back(p);
            std::printf("[SAITEK] Connected %s (kind=%d)\n", p.name.c_str(),
                        static_cast<int>(p.kind));
            fd = -1;
        }
        if (fd >= 0) ::close(fd);
    }
    closedir(dir);
#endif
}

void SaitekPanels::refresh_feature(SaitekPanel &p) {
    if (p.feature_len == 0) {
        p.feature_len = saitek_feature_report_len(p.kind);
        if (p.feature_len == 0) return;
        p.feature[0] = 0x00;
#ifdef _WIN32
        if (p.handle)
            HidD_GetFeature(static_cast<HANDLE>(p.handle), p.feature.data(), static_cast<ULONG>(p.feature_len));
#else
        if (p.fd >= 0) ioctl(p.fd, HIDIOCGFEATURE(p.feature_len), p.feature.data());
#endif
    }
    // These panels suspend after a few seconds unless the host refreshes the
    // display/LED feature report; writing back the last state keeps them alive.
#ifdef _WIN32
    if (p.handle)
        HidD_SetFeature(static_cast<HANDLE>(p.handle), p.feature.data(), static_cast<ULONG>(p.feature_len));
#else
    if (p.fd >= 0) ioctl(p.fd, HIDIOCSFEATURE(p.feature_len), p.feature.data());
#endif
}

void SaitekPanels::set_multi_display(int mode, int alt_ft, int vs_fpm,
                                     int ias_kt, int hdg_deg, int crs_deg,
                                     uint8_t annunciators) {
    for (auto &p : panels_) {
        if (p.kind != SaitekPanelKind::MultiPanel) continue;
        // Verified against the physical panel: report ID 0, five upper digits,
        // five lower digits, the annunciator byte and one pad byte. Any value
        // >= 0x0A blanks a digit (0x0F is what the reference drivers use).
        p.feature.fill(0x0F);
        p.feature[0] = 0x00;  // report ID
        auto digits = [&](int offset, int value, int count) {
            int limit = count == 5 ? 99999 : (count == 4 ? 9999 : 999);
            int v = std::min(std::abs(value), limit);
            for (int d = count - 1; d >= 0; --d) {
                p.feature[static_cast<size_t>(offset + d)] = static_cast<uint8_t>(v % 10);
                v /= 10;
            }
        };
        // The mode dial selects which autopilot setting the upper readout
        // shows, matching the physical panel: ALT/V/S show the altitude and
        // vertical-speed bugs, IAS the speed target, HDG the heading bug and
        // CRS the OBS setting. Only ALT/V/S drives the lower V/S readout.
        switch (mode) {
            case MODE_IAS:
                digits(2, ias_kt, 4); // right-aligned; leading digit stays blank
                break;
            case MODE_HDG:
                digits(3, hdg_deg, 3);
                break;
            case MODE_CRS:
                digits(3, crs_deg, 3);
                break;
            case MODE_VS:
            case MODE_ALT:
            default:
                digits(1, alt_ft, 5);
                // Negative V/S uses the dash glyph in the first lower digit.
                if (vs_fpm < 0) p.feature[6] = 0xEE;
                digits(7, vs_fpm, 4);
                break;
        }
        p.feature[11] = annunciators;
        p.feature[12] = 0x00;
        p.feature_len = 13;
#ifdef _WIN32
        if (p.handle)
            HidD_SetFeature(static_cast<HANDLE>(p.handle), p.feature.data(), 13);
#else
        if (p.fd >= 0) ioctl(p.fd, HIDIOCSFEATURE(13), p.feature.data());
#endif
    }
}

void SaitekPanels::poll(std::vector<SaitekEvent> &out) {
    const auto now = std::chrono::steady_clock::now();
    if (now - last_refresh_ >= std::chrono::milliseconds(500)) {
        for (auto &p : panels_) refresh_feature(p);
        last_refresh_ = now;
    }
    for (auto &p : panels_) {
        bool got = false;
        size_t raw_len = 0;
#ifdef _WIN32
        if (p.handle && p.input_len > 0 && p.io && p.io->event) {
            // HidD_GetInputReport fails with ERROR_GEN_FAILURE on the Pro Flight
            // panels. An overlapped ReadFile is the supported nonblocking path
            // (the same one hidapi uses). Keep one read in flight across polls
            // using a heap-pinned OVERLAPPED and buffer so short button pulses
            // are never missed and stack/vector lifetimes remain valid.
            HANDLE h = static_cast<HANDLE>(p.handle);
            OVERLAPPED &ol = p.io->ol;
            if (!p.read_pending) {
                std::memset(&ol, 0, sizeof(ol));
                ol.hEvent = p.io->event;
                p.io->read_buf.fill(0);
                ResetEvent(ol.hEvent);
                DWORD immediate = 0;
                const BOOL res = ReadFile(h, p.io->read_buf.data(),
                                          static_cast<DWORD>(p.input_len), &immediate, &ol);
                if (res) {
                    got = true;
                    raw_len = immediate > 0 ? static_cast<size_t>(immediate) : p.input_len;
                    p.read_buf = p.io->read_buf;
                } else if (GetLastError() == ERROR_IO_PENDING) {
                    p.read_pending = true;
                }
            }
            if (!got && p.read_pending && WaitForSingleObject(p.io->event, 0) == WAIT_OBJECT_0) {
                DWORD n = 0;
                if (GetOverlappedResult(h, &ol, &n, FALSE) && n > 0) {
                    got = true;
                    raw_len = n;
                    p.read_buf = p.io->read_buf;
                }
                p.read_pending = false;
            }
        }
#else
        if (p.fd >= 0) {
            const ssize_t n = ::read(p.fd, p.read_buf.data(), p.read_buf.size());
            if (n >= 3) { got = true; raw_len = static_cast<size_t>(n); }
        }
#endif
        if (!got) continue;
        std::array<uint8_t, 4> report{};
        // Both hidraw and the HID class driver expose the report-ID byte first.
        // Skipping it is essential: without the shift the mode dial lands in
        // the button byte, the AP button lands in the autothrottle byte and
        // the physical flap/trim levers land in the ignored fourth byte, which
        // makes a perfectly connected panel appear completely dead.
        const size_t off = (raw_len > 3 && p.read_buf[0] == 0x00) ? 1 : 0;
        for (size_t i = 0; i < report.size() && off + i < p.read_buf.size(); ++i)
            report[i] = p.read_buf[off + i];
        const bool have_prev = p.valid;
        const auto prev = p.last;
        p.last = report;
        p.valid = true;
        switch (p.kind) {
            case SaitekPanelKind::SwitchPanel: {
                auto ev = decode_switch_panel(report, prev, have_prev);
                out.insert(out.end(), ev.begin(), ev.end());
                break;
            }
            case SaitekPanelKind::MultiPanel: {
                auto ev = decode_multi_panel(report, prev, have_prev);
                out.insert(out.end(), ev.begin(), ev.end());
                break;
            }
            case SaitekPanelKind::RadioPanel: {
                auto ev = decode_radio_panel(report, prev, have_prev);
                out.insert(out.end(), ev.begin(), ev.end());
                break;
            }
            default: break;
        }
    }
}

bool SaitekPanels::run_selftest() {
    if (saitek_feature_report_len(SaitekPanelKind::SwitchPanel) != 2) return false;
    if (saitek_feature_report_len(SaitekPanelKind::MultiPanel) != 13) return false;
    if (saitek_feature_report_len(SaitekPanelKind::RadioPanel) != 22) return false;

    const std::array<uint8_t, 4> a{0x01, 0x00, 0x04, 0x00};
    const auto sw_init = decode_switch_panel(a, {}, false);
    bool init_bat = false, init_gear_up = false;
    for (const auto &e : sw_init) {
        if (e.kind == SaitekEventKind::Switch && e.code == SW_MASTER_BAT && e.press) init_bat = true;
        if (e.kind == SaitekEventKind::Switch && e.code == SW_GEAR_UP && e.press) init_gear_up = true;
    }
    if (!init_bat || !init_gear_up) return false;

    const std::array<uint8_t, 4> b{0x00, 0x01, 0x08, 0x00};
    const auto sw = decode_switch_panel(b, a, true);
    bool battery_off = false, beacon_on = false, gear_down = false;
    for (const auto &e : sw) {
        if (e.kind == SaitekEventKind::Switch && e.code == SW_MASTER_BAT && !e.press) battery_off = true;
        if (e.kind == SaitekEventKind::Switch && e.code == SW_BEACON && e.press) beacon_on = true;
        if (e.kind == SaitekEventKind::Switch && e.code == SW_GEAR_DOWN && e.press) gear_down = true;
    }
    if (!battery_off || !beacon_on || !gear_down) return false;

    const std::array<uint8_t, 4> m0{0x08, 0x00, 0x00, 0x00};
    const auto m_init = decode_multi_panel(m0, {}, false);
    bool init_hdg = false, init_at_off = false;
    for (const auto &e : m_init) {
        if (e.kind == SaitekEventKind::Mode && e.code == MODE_HDG && e.press) init_hdg = true;
        if (e.kind == SaitekEventKind::Switch && e.code == SW_AUTOTHROTTLE && !e.press) init_at_off = true;
    }
    if (!init_hdg || !init_at_off) return false;

    const std::array<uint8_t, 4> m1{0x80, 0x80, 0x01, 0x00};
    const auto multi = decode_multi_panel(m1, m0, true);
    bool ap = false, flaps_up = false, at_on = false;
    for (const auto &e : multi) {
        if (e.kind == SaitekEventKind::Button && e.code == BTN_AP) ap = true;
        if (e.kind == SaitekEventKind::Switch && e.code == SW_AUTOTHROTTLE && e.press) at_on = true;
        if (e.kind == SaitekEventKind::Encoder && e.code == ENC_FLAPS && e.delta < 0) flaps_up = true;
    }
    const std::array<uint8_t, 4> m2{0x00, 0x00, 0x02, 0x00};
    const auto multi_down = decode_multi_panel(m2, m1, true);
    bool flaps_down = false, at_off = false;
    for (const auto &e : multi_down) {
        if (e.kind == SaitekEventKind::Switch && e.code == SW_AUTOTHROTTLE && !e.press) at_off = true;
        if (e.kind == SaitekEventKind::Encoder && e.code == ENC_FLAPS && e.delta > 0) flaps_down = true;
    }
    if (!ap || !flaps_up || !flaps_down || !at_on || !at_off) return false;

    const std::array<uint8_t, 4> r0{0x00, 0x00, 0x00, 0x00};
    const std::array<uint8_t, 4> r1{0x01, 0x40, 0x01, 0x00};
    const auto radio = decode_radio_panel(r1, r0, true);
    bool com1 = false, act_stby = false, enc = false;
    for (const auto &e : radio) {
        if (e.kind == SaitekEventKind::Mode && e.code == MODE_TOP_COM1) com1 = true;
        if (e.kind == SaitekEventKind::Button && e.code == BTN_TOP_ACT_STBY) act_stby = true;
        if (e.kind == SaitekEventKind::Encoder && e.code == ENC_TOP_SMALL && e.delta > 0) enc = true;
    }
    return com1 && act_stby && enc;
}

} // namespace nspain
