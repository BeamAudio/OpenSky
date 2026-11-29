#include "flight_yoke.hpp"
#include "opentrack_udp.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include <windows.h>
#include <dinput.h>
#elif defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace nspain {
namespace {

constexpr int kAbsX = 0;
constexpr int kAbsY = 1;
constexpr int kAbsZ = 2;
constexpr int kAbsRx = 3;
constexpr int kAbsRy = 4;
constexpr int kAbsRz = 5;
constexpr int kAbsThrottle = 6;
constexpr int kAbsRudder = 7;
constexpr int kAbsHat0X = 16;
constexpr int kAbsHat0Y = 17;

enum LogicalBtn : int {
    LBTN_BRAKE = 0,
    LBTN_RECENTER = 1,
    LBTN_TRIM_DN = 2,
    LBTN_TRIM_UP = 3,
    LBTN_FLAPS_DN = 4,
    LBTN_FLAPS_UP = 5,
    LBTN_PARK_BRK = 6,
    LBTN_AP_DISC = 7,
    LBTN_ZOOM_IN = 8,   // Saitek/Logitech yoke A1 trigger
    LBTN_ZOOM_OUT = 9,  // Saitek/Logitech yoke A2 trigger
};

std::string to_lower_ascii(std::string s) {
    for (char &ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

bool contains_ci(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t *ws) {
    if (!ws || !*ws) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::string format_guid(const GUID &g) {
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "dinput:%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  static_cast<unsigned long>(g.Data1), g.Data2, g.Data3,
                  g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
                  g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return buf;
}

int map_win_button(int idx) {
    switch (idx) {
        case 0: return LBTN_BRAKE;
        case 1: return LBTN_PARK_BRK;
        case 2: return LBTN_TRIM_DN;
        case 3: return LBTN_TRIM_UP;
        case 4: return LBTN_FLAPS_DN;
        case 5: return LBTN_FLAPS_UP;
        case 6: return LBTN_RECENTER;
        case 7: return LBTN_AP_DISC;
        case 8: return LBTN_ZOOM_IN;
        case 9: return LBTN_ZOOM_OUT;
        default: return -1;
    }
}
#elif defined(__linux__)
bool test_bit(const uint8_t *bits, int bit) {
    return (bits[bit / 8] & (1u << (bit % 8))) != 0;
}

int map_evdev_button(uint16_t code) {
    switch (code) {
        case BTN_TRIGGER:
        case BTN_SOUTH:
            return LBTN_BRAKE;
        case BTN_THUMB:
        case BTN_EAST:
            return LBTN_PARK_BRK;
        case BTN_THUMB2:
        case BTN_TL:
        case BTN_TRIGGER_HAPPY5:
            return LBTN_TRIM_DN;
        case BTN_TOP:
        case BTN_TR:
        case BTN_TRIGGER_HAPPY6:
            return LBTN_TRIM_UP;
        case BTN_TOP2:
        case BTN_WEST:
        case BTN_TRIGGER_HAPPY7:
            return LBTN_FLAPS_DN;
        case BTN_PINKIE:
        case BTN_NORTH:
        case BTN_TRIGGER_HAPPY8:
            return LBTN_FLAPS_UP;
        case BTN_BASE:
        case BTN_SELECT:
        case BTN_THUMBL:
            return LBTN_RECENTER;
        case BTN_BASE2:
        case BTN_START:
        case BTN_THUMBR:
            return LBTN_AP_DISC;
        case BTN_BASE3:
        case BTN_TRIGGER_HAPPY1:
        case BTN_TRIGGER_HAPPY3:
            return LBTN_ZOOM_IN;
        case BTN_BASE4:
        case BTN_TRIGGER_HAPPY2:
        case BTN_TRIGGER_HAPPY4:
            return LBTN_ZOOM_OUT;
        default:
            return -1;
    }
}
#endif

} // namespace

YokeDeviceRole YokeDeviceState::classify_role(const std::string &dev_name,
                                             const std::array<YokeAxisCalib, kMaxAbs> &ax,
                                             bool has_joystick_btns, bool has_gamepad_btns) {
    const std::string low = to_lower_ascii(dev_name);
    const bool saitek_family = contains_ci(low, "saitek") || contains_ci(low, "logitech");
    const bool saitek_hotas = saitek_family &&
        (contains_ci(low, "x52") || contains_ci(low, "x55") || contains_ci(low, "x56") ||
         contains_ci(low, "cyborg") || contains_ci(low, "flight force") || contains_ci(low, "hotas"));
    if (saitek_hotas) return YokeDeviceRole::YokeOrStick;
    if (contains_ci(low, "rudder") || contains_ci(low, "pedal")) {
        return YokeDeviceRole::RudderPedals;
    }
    if ((contains_ci(low, "throttle") || contains_ci(low, "quadrant")) &&
        !contains_ci(low, "yoke") && !contains_ci(low, "hotas") && !contains_ci(low, "stick")) {
        return YokeDeviceRole::ThrottleQuadrant;
    }
    // Buttonless 3-axis rudder pedals often expose uncentered X/Y toe brakes at minimum + RZ rudder.
    const bool has_yaw = ax[kAbsRz].present || ax[kAbsRudder].present;
    if (!has_joystick_btns && !has_gamepad_btns && has_yaw && ax[kAbsX].present && ax[kAbsY].present) {
        const double nx = normalize_bipolar(ax[kAbsX]);
        const double ny = normalize_bipolar(ax[kAbsY]);
        if (nx < -0.75 && ny < -0.75) return YokeDeviceRole::RudderPedals;
    }
    return YokeDeviceRole::YokeOrStick;
}

void YokeDeviceState::assign_default_mapping(bool has_joystick_btns, bool has_gamepad_btns) {
    roll_axis = pitch_axis = rudder_axis = throttle_axis = mixture_axis = -1;
    brake_left_axis = brake_right_axis = hat_x_axis = hat_y_axis = -1;
    role = classify_role(name, axes, has_joystick_btns, has_gamepad_btns);
    // Pro Flight Yoke rockers report flap-down on raw button 4 and flap-up on
    // raw button 5, opposite to the generic mapping. Keep other devices as-is.
    const std::string low = to_lower_ascii(name);
    invert_flaps = (contains_ci(low, "saitek") || contains_ci(low, "logitech")) &&
                   contains_ci(low, "yoke") && role == YokeDeviceRole::YokeOrStick;

    auto has = [&](int c) { return c >= 0 && c < kMaxAbs && axes[static_cast<size_t>(c)].present; };
    if (role == YokeDeviceRole::RudderPedals) {
        if (has(kAbsRz)) rudder_axis = kAbsRz;
        else if (has(kAbsRudder)) rudder_axis = kAbsRudder;
        else if (has(kAbsZ)) rudder_axis = kAbsZ;
        if (has(kAbsX) && has(kAbsY)) {
            const std::string low = to_lower_ascii(name);
            // Thrustmaster TFRP swaps right/left compared to Saitek/Logitech pedals.
            if (contains_ci(low, "thrustmaster") || contains_ci(low, "t-rudder") || contains_ci(low, "tfrp")) {
                brake_right_axis = kAbsX;
                brake_left_axis = kAbsY;
            } else {
                brake_left_axis = kAbsX;
                brake_right_axis = kAbsY;
            }
        }
        return;
    }

    if (role == YokeDeviceRole::ThrottleQuadrant) {
        if (has(kAbsThrottle)) throttle_axis = kAbsThrottle;
        else if (has(kAbsZ)) throttle_axis = kAbsZ;
        else if (has(kAbsX)) throttle_axis = kAbsX;
        if (has(kAbsRy)) mixture_axis = kAbsRy;
        else if (has(kAbsY) && throttle_axis != kAbsY) mixture_axis = kAbsY;
        return;
    }

    if (has(kAbsX)) roll_axis = kAbsX;
    if (has(kAbsY)) pitch_axis = kAbsY;
    if (has(kAbsHat0X)) hat_x_axis = kAbsHat0X;
    if (has(kAbsHat0Y)) hat_y_axis = kAbsHat0Y;

    if (has_gamepad_btns && !has_joystick_btns && has(kAbsRx) && has(kAbsRy)) {
        // Dual-stick gamepad: left stick X/Y = roll/pitch, right stick X = rudder, triggers Z/RZ = brakes.
        rudder_axis = kAbsRx;
        if (has(kAbsZ)) brake_left_axis = kAbsZ;
        if (has(kAbsRz)) brake_right_axis = kAbsRz;
        return;
    }

    if (has(kAbsRz)) rudder_axis = kAbsRz;
    else if (has(kAbsRudder)) rudder_axis = kAbsRudder;

    if (has(kAbsThrottle)) throttle_axis = kAbsThrottle;
    else if (has(kAbsZ)) throttle_axis = kAbsZ;

    // Desktop flight yokes with levers (CH Flight Sim Yoke, Logitech/Saitek Yoke + Quadrant) expose mixture on ABS_RY.
    if (has(kAbsRy) && mixture_axis < 0) mixture_axis = kAbsRy;
}

double YokeDeviceState::normalize_bipolar(const YokeAxisCalib &a) {
    if (!a.present || a.max_val <= a.min_val) return 0.0;
    const double mid = a.has_tare
        ? static_cast<double>(a.tare_center)
        : 0.5 * (static_cast<double>(a.min_val) + static_cast<double>(a.max_val));
    const double v = static_cast<double>(a.value);
    if (v >= mid) {
        const double span_hi = std::max(1.0, static_cast<double>(a.max_val) - mid);
        return std::clamp((v - mid) / span_hi, 0.0, 1.0);
    }
    const double span_lo = std::max(1.0, mid - static_cast<double>(a.min_val));
    return std::clamp((v - mid) / span_lo, -1.0, 0.0);
}

double YokeDeviceState::normalize_unipolar(const YokeAxisCalib &a, bool invert) {
    if (!a.present || a.max_val <= a.min_val) return 0.0;
    const double span = static_cast<double>(a.max_val) - static_cast<double>(a.min_val);
    double u = std::clamp((static_cast<double>(a.value) - static_cast<double>(a.min_val)) / span, 0.0, 1.0);
    return invert ? (1.0 - u) : u;
}

void YokeDeviceState::calibrate_center() {
    auto tare_axis = [&](int code) {
        if (code < 0 || code >= kMaxAbs) return;
        auto &a = axes[static_cast<size_t>(code)];
        if (!a.present || a.max_val <= a.min_val) return;
        const double nominal = 0.5 * (static_cast<double>(a.min_val) + static_cast<double>(a.max_val));
        const double span = static_cast<double>(a.max_val) - static_cast<double>(a.min_val);
        // Reject runaway calibration if the user is holding the yoke near full lock.
        if (std::abs(static_cast<double>(a.value) - nominal) <= span * 0.28) {
            a.tare_center = a.value;
            a.has_tare = true;
        }
    };
    tare_axis(roll_axis);
    tare_axis(pitch_axis);
    tare_axis(rudder_axis);
}

void YokeDeviceState::reset_calibration() {
    for (auto &a : axes) a.has_tare = false;
}

YokeState FlightYokeInput::evaluate_devices(std::vector<YokeDeviceState> &devices, const YokeConfig &cfg) {
    YokeState st{};
    const double dz = std::clamp(cfg.deadzone, 0.0, 0.25);
    const double crv = std::clamp(cfg.curve, 0.0, 0.85);
    double best_yoke_mag = -1.0;

    for (auto &d : devices) {
        st.connected = true;
        ++st.device_count;
        if (!st.device_summary.empty()) st.device_summary += " + ";
        st.device_summary += d.name;

        if (d.roll_axis >= 0 && d.pitch_axis >= 0) {
            const double rx = OpenTrackUDP::apply_axis_curve(
                YokeDeviceState::normalize_bipolar(d.axes[static_cast<size_t>(d.roll_axis)]), dz, crv, cfg.invert_roll);
            const double ry = OpenTrackUDP::apply_axis_curve(
                YokeDeviceState::normalize_bipolar(d.axes[static_cast<size_t>(d.pitch_axis)]), dz, crv, cfg.invert_pitch);
            const double mag = std::hypot(rx, ry);
            if (!st.has_yoke || mag > best_yoke_mag) {
                st.has_yoke = true;
                st.primary_name = d.name;
                st.roll = rx;
                st.pitch = ry;
                best_yoke_mag = mag;
            }
        }
        if (d.rudder_axis >= 0) {
            const double rud = OpenTrackUDP::apply_axis_curve(
                YokeDeviceState::normalize_bipolar(d.axes[static_cast<size_t>(d.rudder_axis)]), dz, crv, cfg.invert_rudder);
            if (!st.has_rudder || d.role == YokeDeviceRole::RudderPedals || std::abs(rud) > std::abs(st.rudder)) {
                st.has_rudder = true;
                if (st.primary_name.empty()) st.primary_name = d.name;
                st.rudder = rud;
            }
        }
        if (d.throttle_axis >= 0) {
            const double thr = YokeDeviceState::normalize_unipolar(
                d.axes[static_cast<size_t>(d.throttle_axis)], cfg.invert_throttle);
            if (!st.has_throttle || d.role == YokeDeviceRole::ThrottleQuadrant) {
                st.has_throttle = true;
                if (st.primary_name.empty()) st.primary_name = d.name;
                st.throttle = thr;
            }
        }
        if (d.mixture_axis >= 0) {
            st.has_mixture = true;
            st.mixture = YokeDeviceState::normalize_unipolar(
                d.axes[static_cast<size_t>(d.mixture_axis)], cfg.invert_throttle);
        }
        if (d.brake_left_axis >= 0 || d.brake_right_axis >= 0) {
            st.has_brakes = true;
            auto shape_brk = [&](int ax) {
                if (ax < 0) return 0.0;
                const double raw = YokeDeviceState::normalize_unipolar(d.axes[static_cast<size_t>(ax)], false);
                return raw <= 0.06 ? 0.0 : std::clamp((raw - 0.06) / 0.94, 0.0, 1.0);
            };
            st.brake_left = std::max(st.brake_left, shape_brk(d.brake_left_axis));
            st.brake_right = std::max(st.brake_right, shape_brk(d.brake_right_axis));
        }
        if (d.hat_x_axis >= 0) st.hat_x += YokeDeviceState::normalize_bipolar(d.axes[static_cast<size_t>(d.hat_x_axis)]);
        if (d.hat_y_axis >= 0) st.hat_y += YokeDeviceState::normalize_bipolar(d.axes[static_cast<size_t>(d.hat_y_axis)]);

        auto edge = [&](int slot) { return d.buttons[slot] && !d.prev_buttons[slot]; };
        if (d.buttons[LBTN_BRAKE]) st.brake_held = true;
        if (edge(LBTN_PARK_BRK)) st.parking_brake_pressed = true;
        if (edge(d.invert_flaps ? LBTN_FLAPS_UP : LBTN_FLAPS_DN)) st.flaps_down_pressed = true;
        if (edge(d.invert_flaps ? LBTN_FLAPS_DN : LBTN_FLAPS_UP)) st.flaps_up_pressed = true;
        if (edge(LBTN_RECENTER)) st.recenter_pressed = true;
        if (edge(LBTN_AP_DISC)) st.ap_disc_pressed = true;
        if (edge(LBTN_ZOOM_IN)) st.zoom_in_pressed = true;
        if (edge(LBTN_ZOOM_OUT)) st.zoom_out_pressed = true;
        st.trim_rate += (d.buttons[LBTN_TRIM_UP] ? 1.0 : 0.0) - (d.buttons[LBTN_TRIM_DN] ? 1.0 : 0.0);
        d.prev_buttons = d.buttons;
    }

    st.hat_x = std::clamp(st.hat_x, -1.0, 1.0);
    st.hat_y = std::clamp(st.hat_y, -1.0, 1.0);
    st.trim_rate = std::clamp(st.trim_rate, -1.0, 1.0);
    return st;
}

FlightYokeInput::~FlightYokeInput() {
    shutdown();
}

void FlightYokeInput::close_index(size_t i) {
#ifdef _WIN32
    if (i < platform_handles_.size() && platform_handles_[i]) {
        auto *dev = static_cast<IDirectInputDevice8W *>(platform_handles_[i]);
        dev->Unacquire();
        dev->Release();
    }
    if (i < platform_handles_.size()) platform_handles_.erase(platform_handles_.begin() + static_cast<ptrdiff_t>(i));
#elif defined(__linux__)
    if (i < fds_.size() && fds_[i] >= 0) close(fds_[i]);
#endif
    if (i < devs_.size()) {
        std::printf("[YOKE] Disconnected %s (%s)\n", devs_[i].name.c_str(), devs_[i].path.c_str());
        devs_.erase(devs_.begin() + static_cast<ptrdiff_t>(i));
    }
    if (i < fds_.size()) fds_.erase(fds_.begin() + static_cast<ptrdiff_t>(i));
}

void FlightYokeInput::shutdown() {
#ifdef _WIN32
    for (void *h : platform_handles_) {
        if (h) {
            auto *dev = static_cast<IDirectInputDevice8W *>(h);
            dev->Unacquire();
            dev->Release();
        }
    }
    platform_handles_.clear();
    if (di_ctx_) {
        static_cast<IDirectInput8W *>(di_ctx_)->Release();
        di_ctx_ = nullptr;
    }
    if (di_hwnd_) {
        DestroyWindow(static_cast<HWND>(di_hwnd_));
        di_hwnd_ = nullptr;
    }
#elif defined(__linux__)
    for (int fd : fds_) if (fd >= 0) close(fd);
#endif
    fds_.clear();
    devs_.clear();
    state_ = {};
}

void FlightYokeInput::calibrate_center() {
    for (auto &d : devs_) d.calibrate_center();
}

void FlightYokeInput::reset_calibration() {
    for (auto &d : devs_) d.reset_calibration();
}

void FlightYokeInput::rescan() {
#ifdef _WIN32
    if (!di_hwnd_) {
        di_hwnd_ = CreateWindowExW(0, L"STATIC", L"OpenSkyDI", 0, 0, 0, 0, 0,
                                   HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    if (!di_ctx_) {
        IDirectInput8W *di = nullptr;
        if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION,
                                      IID_IDirectInput8W, reinterpret_cast<void **>(&di), nullptr)) || !di) {
            return;
        }
        di_ctx_ = di;
    }
    auto *di = static_cast<IDirectInput8W *>(di_ctx_);

    struct EnumCtx {
        FlightYokeInput *self;
        IDirectInput8W *di;
    } ectx{this, di};

    auto enum_cb = [](LPCDIDEVICEINSTANCEW inst, LPVOID ref) -> BOOL {
        auto *ctx = static_cast<EnumCtx *>(ref);
        FlightYokeInput *self = ctx->self;
        if (self->devs_.size() >= 8) return DIENUM_STOP;

        const std::string path = format_guid(inst->guidInstance);
        for (const auto &d : self->devs_) {
            if (d.path == path) return DIENUM_CONTINUE;
        }

        IDirectInputDevice8W *pdev = nullptr;
        if (FAILED(ctx->di->CreateDevice(inst->guidInstance, &pdev, nullptr)) || !pdev) {
            return DIENUM_CONTINUE;
        }
        if (FAILED(pdev->SetDataFormat(&c_dfDIJoystick2)) ||
            (self->di_hwnd_ && FAILED(pdev->SetCooperativeLevel(static_cast<HWND>(self->di_hwnd_),
                                                                DISCL_BACKGROUND | DISCL_NONEXCLUSIVE)))) {
            pdev->Release();
            return DIENUM_CONTINUE;
        }

        YokeDeviceState dev;
        dev.path = path;
        dev.name = wide_to_utf8(inst->tszProductName);
        if (dev.name.empty()) dev.name = "USB Flight Controller";

        struct AxisEnumCtx {
            IDirectInputDevice8W *pdev;
            YokeDeviceState *dev;
            int slider_idx = 0;
        } actx{pdev, &dev, 0};

        auto obj_cb = [](LPCDIDEVICEOBJECTINSTANCEW obj, LPVOID aref) -> BOOL {
            auto *a = static_cast<AxisEnumCtx *>(aref);
            int slot = -1;
            if (IsEqualGUID(obj->guidType, GUID_XAxis)) slot = kAbsX;
            else if (IsEqualGUID(obj->guidType, GUID_YAxis)) slot = kAbsY;
            else if (IsEqualGUID(obj->guidType, GUID_ZAxis)) slot = kAbsZ;
            else if (IsEqualGUID(obj->guidType, GUID_RxAxis)) slot = kAbsRx;
            else if (IsEqualGUID(obj->guidType, GUID_RyAxis)) slot = kAbsRy;
            else if (IsEqualGUID(obj->guidType, GUID_RzAxis)) slot = kAbsRz;
            else if (IsEqualGUID(obj->guidType, GUID_Slider)) {
                slot = (a->slider_idx == 0) ? kAbsThrottle : kAbsRudder;
                ++a->slider_idx;
            }
            if (slot < 0 || slot >= YokeDeviceState::kMaxAbs) return DIENUM_CONTINUE;

            DIPROPRANGE rng{};
            rng.diph.dwSize = sizeof(DIPROPRANGE);
            rng.diph.dwHeaderSize = sizeof(DIPROPHEADER);
            rng.diph.dwObj = obj->dwType;
            rng.diph.dwHow = DIPH_BYID;
            if (SUCCEEDED(a->pdev->GetProperty(DIPROP_RANGE, &rng.diph)) &&
                rng.lMax > rng.lMin && rng.lMin > -10000000 && rng.lMax < 10000000) {
                a->dev->axes[static_cast<size_t>(slot)].present = true;
                a->dev->axes[static_cast<size_t>(slot)].min_val = static_cast<int32_t>(rng.lMin);
                a->dev->axes[static_cast<size_t>(slot)].max_val = static_cast<int32_t>(rng.lMax);
                a->dev->axes[static_cast<size_t>(slot)].value = static_cast<int32_t>((rng.lMin + rng.lMax) / 2);
            } else {
                rng.lMin = 0;
                rng.lMax = 65535;
                a->pdev->SetProperty(DIPROP_RANGE, &rng.diph);
                a->dev->axes[static_cast<size_t>(slot)].present = true;
                a->dev->axes[static_cast<size_t>(slot)].min_val = 0;
                a->dev->axes[static_cast<size_t>(slot)].max_val = 65535;
                a->dev->axes[static_cast<size_t>(slot)].value = 32767;
            }
            return DIENUM_CONTINUE;
        };

        pdev->EnumObjects(obj_cb, &actx, DIDFT_AXIS);
        DIDEVCAPS caps{};
        caps.dwSize = sizeof(caps);
        pdev->GetCapabilities(&caps);
        if (caps.dwPOVs > 0) {
            dev.axes[kAbsHat0X] = {true, -1000, 1000, 0, 0, false};
            dev.axes[kAbsHat0Y] = {true, -1000, 1000, 0, 0, false};
        }

        const std::string low = to_lower_ascii(dev.name);
        const bool is_gamepad = contains_ci(low, "xbox") || contains_ci(low, "gamepad") || contains_ci(low, "controller");
        dev.assign_default_mapping(!is_gamepad && caps.dwButtons > 0, is_gamepad);

        pdev->Acquire();
        std::printf("[YOKE] Connected %s (%s) role=%d roll=%d pitch=%d rud=%d thr=%d mix=%d brk=%d/%d\n",
                    dev.name.c_str(), dev.path.c_str(), static_cast<int>(dev.role),
                    dev.roll_axis, dev.pitch_axis, dev.rudder_axis,
                    dev.throttle_axis, dev.mixture_axis, dev.brake_left_axis, dev.brake_right_axis);
        self->devs_.push_back(std::move(dev));
        self->platform_handles_.push_back(pdev);
        return DIENUM_CONTINUE;
    };

    di->EnumDevices(DI8DEVCLASS_GAMECTRL, enum_cb, &ectx, DIEDFL_ATTACHEDONLY);
#elif defined(__linux__)
    std::error_code ec;
    const std::filesystem::path dir("/dev/input");
    if (!std::filesystem::exists(dir, ec)) return;

    std::vector<std::string> paths;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        const std::string fname = entry.path().filename().string();
        if (fname.rfind("event", 0) == 0) paths.push_back(entry.path().string());
    }
    std::sort(paths.begin(), paths.end());

    static std::vector<std::string> warned_paths;
    for (const std::string &path : paths) {
        if (devs_.size() >= 8) break;
        bool already_open = false;
        for (const auto &d : devs_) if (d.path == path) { already_open = true; break; }
        if (already_open) continue;

        const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            if (errno == EACCES &&
                std::find(warned_paths.begin(), warned_paths.end(), path) == warned_paths.end()) {
                warned_paths.push_back(path);
            }
            continue;
        }

        uint8_t ev_bits[(EV_MAX + 7) / 8] = {};
        uint8_t abs_bits[(ABS_MAX + 7) / 8] = {};
        uint8_t key_bits[(KEY_MAX + 7) / 8] = {};
        uint8_t prop_bits[(INPUT_PROP_MAX + 7) / 8] = {};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0 || !test_bit(ev_bits, EV_ABS)) {
            close(fd);
            continue;
        }
        ioctl(fd, EVIOCGPROP(sizeof(prop_bits)), prop_bits);
        if (test_bit(prop_bits, INPUT_PROP_ACCELEROMETER)) {
            close(fd);
            continue;
        }
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);
        if (test_bit(ev_bits, EV_KEY)) ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits);

        // Exclude mice, touchpads, touchscreens, and styluses cleanly.
        if (test_bit(key_bits, BTN_LEFT) || test_bit(key_bits, BTN_TOOL_FINGER) || test_bit(key_bits, BTN_TOUCH)) {
            close(fd);
            continue;
        }

        char raw_name[128] = "USB Flight Controller";
        if (ioctl(fd, EVIOCGNAME(sizeof(raw_name)), raw_name) < 0) {
            std::snprintf(raw_name, sizeof(raw_name), "USB Flight Controller");
        }
        const std::string name_str(raw_name);
        const std::string low_name = to_lower_ascii(name_str);

        bool has_joy_btns = false;
        for (int b = BTN_JOYSTICK; b < BTN_GAMEPAD; ++b) {
            if (test_bit(key_bits, b)) { has_joy_btns = true; break; }
        }
        for (int b = BTN_TRIGGER_HAPPY; b < BTN_TRIGGER_HAPPY + 16 && !has_joy_btns; ++b) {
            if (test_bit(key_bits, b)) { has_joy_btns = true; break; }
        }
        bool has_pad_btns = false;
        for (int b = BTN_GAMEPAD; b <= BTN_THUMBR; ++b) {
            if (test_bit(key_bits, b)) { has_pad_btns = true; break; }
        }
        const bool has_flight_axes =
            test_bit(abs_bits, ABS_THROTTLE) || test_bit(abs_bits, ABS_RUDDER) ||
            test_bit(abs_bits, ABS_RZ) || test_bit(abs_bits, ABS_Z) ||
            (test_bit(abs_bits, ABS_X) && test_bit(abs_bits, ABS_Y));
        const bool flight_named =
            contains_ci(low_name, "yoke") || contains_ci(low_name, "flight") ||
            contains_ci(low_name, "rudder") || contains_ci(low_name, "pedal") ||
            contains_ci(low_name, "throttle") || contains_ci(low_name, "quadrant") ||
            contains_ci(low_name, "hotas") || contains_ci(low_name, "joystick") ||
            contains_ci(low_name, "honeycomb") || contains_ci(low_name, "saitek") ||
            contains_ci(low_name, "thrustmaster") || contains_ci(low_name, "virpil") ||
            contains_ci(low_name, "vkb");

        if (!has_flight_axes || (!has_joy_btns && !has_pad_btns && !flight_named)) {
            close(fd);
            continue;
        }

        YokeDeviceState dev;
        dev.path = path;
        dev.name = name_str;
        for (int c = 0; c < YokeDeviceState::kMaxAbs; ++c) {
            if (!test_bit(abs_bits, c)) continue;
            input_absinfo info{};
            if (ioctl(fd, EVIOCGABS(c), &info) == 0 && info.maximum > info.minimum) {
                dev.axes[static_cast<size_t>(c)].present = true;
                dev.axes[static_cast<size_t>(c)].min_val = info.minimum;
                dev.axes[static_cast<size_t>(c)].max_val = info.maximum;
                dev.axes[static_cast<size_t>(c)].value = info.value;
            }
        }
        dev.assign_default_mapping(has_joy_btns, has_pad_btns);
        std::printf("[YOKE] Connected %s (%s) role=%d roll=%d pitch=%d rud=%d thr=%d mix=%d brk=%d/%d\n",
                    dev.name.c_str(), dev.path.c_str(), static_cast<int>(dev.role),
                    dev.roll_axis, dev.pitch_axis, dev.rudder_axis,
                    dev.throttle_axis, dev.mixture_axis, dev.brake_left_axis, dev.brake_right_axis);
        devs_.push_back(std::move(dev));
        fds_.push_back(fd);
    }
#endif
}

void FlightYokeInput::poll(const YokeConfig &cfg) {
#ifdef _WIN32
    const auto now_s = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (next_scan_s_ < 0.0 || now_s >= next_scan_s_) {
        static UINT last_raw_count = UINT_MAX;
        UINT raw_count = 0;
        GetRawInputDeviceList(nullptr, &raw_count, sizeof(RAWINPUTDEVICELIST));
        if (next_scan_s_ < 0.0 || raw_count != last_raw_count) {
            last_raw_count = raw_count;
            rescan();
        }
        next_scan_s_ = now_s + 2.5;
    }

    for (size_t i = 0; i < devs_.size();) {
        auto *pdev = static_cast<IDirectInputDevice8W *>(platform_handles_[i]);
        if (!pdev) { close_index(i); continue; }
        HRESULT hr = pdev->Poll();
        if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
            pdev->Acquire();
            hr = pdev->Poll();
        }
        DIJOYSTATE2 js{};
        if (SUCCEEDED(hr) || hr == DI_NOEFFECT) {
            hr = pdev->GetDeviceState(sizeof(js), &js);
            if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
                pdev->Acquire();
                hr = pdev->GetDeviceState(sizeof(js), &js);
            }
        }
        if (hr == static_cast<HRESULT>(DIERR_UNPLUGGED) || hr == static_cast<HRESULT>(DIERR_NOTFOUND)) {
            close_index(i);
            continue;
        }
        if (SUCCEEDED(hr)) {
            auto set_ax = [&](int slot, LONG val) {
                if (devs_[i].axes[static_cast<size_t>(slot)].present) {
                    devs_[i].axes[static_cast<size_t>(slot)].value = static_cast<int32_t>(val);
                }
            };
            set_ax(kAbsX, js.lX);
            set_ax(kAbsY, js.lY);
            set_ax(kAbsZ, js.lZ);
            set_ax(kAbsRx, js.lRx);
            set_ax(kAbsRy, js.lRy);
            set_ax(kAbsRz, js.lRz);
            set_ax(kAbsThrottle, js.rglSlider[0]);
            set_ax(kAbsRudder, js.rglSlider[1]);

            if (devs_[i].axes[kAbsHat0X].present && devs_[i].axes[kAbsHat0Y].present) {
                const DWORD pov = js.rgdwPOV[0];
                if (LOWORD(pov) == 0xFFFF) {
                    devs_[i].axes[kAbsHat0X].value = 0;
                    devs_[i].axes[kAbsHat0Y].value = 0;
                } else {
                    const double rad = static_cast<double>(pov) * 0.01 * (3.14159265358979323846 / 180.0);
                    devs_[i].axes[kAbsHat0X].value = static_cast<int32_t>(std::lround(std::sin(rad) * 1000.0));
                    devs_[i].axes[kAbsHat0Y].value = static_cast<int32_t>(std::lround(-std::cos(rad) * 1000.0));
                }
            }

            devs_[i].buttons.fill(false);
            for (int b = 0; b < 32; ++b) {
                if ((js.rgbButtons[b] & 0x80) != 0) {
                    const int slot = map_win_button(b);
                    if (slot >= 0 && slot < YokeDeviceState::kMaxBtns) {
                        devs_[i].buttons[static_cast<size_t>(slot)] = true;
                    }
                }
            }
        }
        ++i;
    }
#elif defined(__linux__)
    const auto now_s = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (next_scan_s_ < 0.0 || now_s >= next_scan_s_) {
        rescan();
        next_scan_s_ = now_s + 1.5;
    }

    for (size_t i = 0; i < devs_.size();) {
        bool unplugged = false;
        input_event ev[32];
        while (true) {
            const ssize_t rd = read(fds_[i], ev, sizeof(ev));
            if (rd < 0) {
                if (errno == EAGAIN || errno == EINTR) break;
                unplugged = true;
                break;
            }
            if (rd == 0) {
                unplugged = true;
                break;
            }
            const int n = static_cast<int>(rd / static_cast<ssize_t>(sizeof(input_event)));
            for (int k = 0; k < n; ++k) {
                if (ev[k].type == EV_ABS && ev[k].code < YokeDeviceState::kMaxAbs) {
                    devs_[i].axes[ev[k].code].value = ev[k].value;
                } else if (ev[k].type == EV_KEY) {
                    const int slot = map_evdev_button(ev[k].code);
                    if (slot >= 0 && slot < YokeDeviceState::kMaxBtns) {
                        devs_[i].buttons[static_cast<size_t>(slot)] = (ev[k].value != 0);
                    }
                }
            }
        }
        if (unplugged) close_index(i);
        else ++i;
    }
#endif
    state_ = evaluate_devices(devs_, cfg);
}

bool FlightYokeInput::run_selftest() {
    auto mk_axis = [](int32_t lo, int32_t hi, int32_t val) {
        return YokeAxisCalib{true, lo, hi, val, 0, false};
    };

    // 1. Flight yoke with asymmetric off-center pot tare calibration + trim rocker + throttle/mixture levers.
    YokeDeviceState yoke;
    yoke.name = "Logitech Saitek Pro Flight Yoke";
    yoke.axes[0] = mk_axis(0, 1023, 540);   // ABS_X roll resting off-center at 540
    yoke.axes[1] = mk_axis(0, 1023, 500);   // ABS_Y pitch resting off-center at 500
    yoke.axes[2] = mk_axis(0, 255, 192);    // ABS_Z throttle 75%
    yoke.axes[4] = mk_axis(0, 255, 255);    // ABS_RY mixture full rich
    yoke.assign_default_mapping(true, false);
    if (yoke.role != YokeDeviceRole::YokeOrStick || yoke.roll_axis != 0 ||
        yoke.pitch_axis != 1 || yoke.throttle_axis != 2 || yoke.mixture_axis != 4) {
        return false;
    }
    yoke.calibrate_center();
    YokeConfig cfg{};
    cfg.deadzone = 0.05;
    cfg.curve = 0.35;

    // 2. Separate USB rudder pedals with uncentered toe brakes should NOT clobber yoke roll/pitch.
    YokeDeviceState pedals;
    pedals.name = "Saitek Pro Flight Rudder Pedals";
    pedals.axes[0] = mk_axis(0, 127, 0);    // Left toe brake released
    pedals.axes[1] = mk_axis(0, 127, 64);   // Right toe brake half pressed
    pedals.axes[5] = mk_axis(0, 511, 383);  // ABS_RZ right rudder ~50%
    pedals.assign_default_mapping(false, false);
    if (pedals.role != YokeDeviceRole::RudderPedals || pedals.roll_axis >= 0 || pedals.rudder_axis != 5) {
        return false;
    }

    std::vector<YokeDeviceState> pair{yoke, pedals};
    pair[0].buttons[LBTN_PARK_BRK] = true;
    pair[0].buttons[LBTN_TRIM_UP] = true;
    const YokeState s0 = evaluate_devices(pair, cfg);
    if (!s0.connected || !s0.has_yoke || !s0.has_rudder || !s0.has_throttle || !s0.has_mixture || !s0.has_brakes ||
        std::abs(s0.roll) > 1e-6 || std::abs(s0.pitch) > 1e-6 ||
        s0.rudder <= 0.25 || std::abs(s0.throttle - 192.0 / 255.0) > 0.01 ||
        s0.brake_left > 1e-6 || s0.brake_right < 0.40 ||
        !s0.parking_brake_pressed || s0.trim_rate != 1.0) {
        return false;
    }

    // 3. Asymmetric full-lock check after tare + edge-trigger clear on held button.
    pair[0].axes[0].value = 1023;
    pair[0].axes[1].value = 0;
    const YokeState s1 = evaluate_devices(pair, cfg);
    if (std::abs(s1.roll - 1.0) > 1e-5 || std::abs(s1.pitch - (-1.0)) > 1e-5 || s1.parking_brake_pressed) {
        return false;
    }

    // 4. A1/A2 triggers produce zoom edges; the Saitek rocker swap yields the
    //    correct flap direction without changing the generic button mapping.
    YokeDeviceState triggers = yoke;
    triggers.invert_flaps = true;
    triggers.prev_buttons.fill(false);
    triggers.buttons[LBTN_ZOOM_IN] = true;
    triggers.buttons[LBTN_FLAPS_UP] = true; // physically flap-down on a Saitek yoke
    std::vector<YokeDeviceState> single{triggers};
    const YokeState s2 = evaluate_devices(single, cfg);
    if (!s2.zoom_in_pressed || s2.zoom_out_pressed ||
        !s2.flaps_down_pressed || s2.flaps_up_pressed) {
        return false;
    }

    std::printf("[YOKE SELFTEST OK] Evdev classification, tare calibration, pedal brakes, S-curve, A1/A2 zoom & Saitek flap polarity verified\n");
    return true;
}

} // namespace nspain
