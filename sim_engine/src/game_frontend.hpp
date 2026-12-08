#pragma once

#include "aircraft_hud.hpp"
#include "aircraft_session.hpp"
#include "gl_loader.hpp"
#include "math3d.hpp"
#include "pack_reader.hpp"
#include "platform_window.hpp"
#include "regional_atmosphere.hpp"
#include "update_checker.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nsim {
class SkyAndClouds;

class GameFrontend {
public:
    using Location = AircraftLocation;
    using FlightLogEntry = FleetFlightLogEntry;
    using PassportStamp = FleetPassportStamp;
    enum class Request { None, Walk, Board, Park, SelectAircraft, Editor, WatchReplay, Quit };
    enum class ReplayAction { None, TogglePlay, Speed05, Speed1, Speed2, Speed4, Back10, Fwd10, SwitchView, Exit };

    ~GameFrontend();
    bool init(const PackReader &pack, const std::string &shader_root, const std::string &asset_root,
              std::filesystem::path profile_file, const AircraftPackage &aircraft,
              const std::filesystem::path &legacy_profile_file = {});
    void draw_menu(AircraftAndHud &aircraft, SkyAndClouds &sky, const PlatformWindow &win,
                   bool preparing_airfield, int &time_of_day,
                   RegionalAtmosphere *reg_atmo = nullptr, double sim_time_sec = 0.0);
    void set_aircraft_choices(const std::vector<AircraftPackage> &choices, const std::string &load_error);
    const std::string &requested_aircraft() const { return requested_aircraft_; }
    void focus_weather(const Vec4 &geo);
    void focus_map(const AirportInfo &airport) { focus_airport(airport, 48.0f); }
    void set_demo_view(int page_idx, double lat, double lon, float zoom, const std::string &selected_ap = "", bool show_weather = true);
    void add_demo_route_airport(const AirportInfo &airport);
    void set_demo_walk(double lat, double lon, double alt, float yaw, float pitch, bool inspecting = false);
    bool capture_world(AircraftAndHud &aircraft, SkyAndClouds &sky, const PlatformWindow &win,
                       int &time_of_day, RegionalAtmosphere *weather, const std::string &path, double sim_time_sec = 0.0);
    void draw_walk(AircraftAndHud &aircraft, const PlatformWindow &win,
                   const RegionalAtmosphere *reg_atmo = nullptr);
    void draw_navigation(AircraftAndHud &aircraft, const PlatformWindow &win);
    ReplayAction draw_replay_bar(AircraftAndHud &aircraft, const PlatformWindow &win,
                                 const std::string &title, double cur_t, double total_t,
                                 bool playing, float speed_mult, int view_mode,
                                 double *out_seek_t = nullptr);
    void set_replay_available(bool available) { replay_available_ = available; }
    // Automatic startup check; empty notice means up-to-date or offline.
    void set_update_notice(const UpdateNotice &notice) {
        update_notice_ = notice;
        update_dismissed_ = false;
    }
    void draw_loading_screen(AircraftAndHud &aircraft, int w, int h,
                             const char *title, const char *stage, float progress01);
    void toggle_tutorial() { tutorial_open_ = !tutorial_open_; }
    bool tutorial_open() const { return tutorial_open_; }
    void toggle_kneeboard() { kneeboard_open_ = !kneeboard_open_; }
    bool kneeboard_open() const { return kneeboard_open_; }
    void step_walk(const PlatformWindow &win, double dt);
    void step_flight(AircraftAndHud &aircraft, double dt);
    void open_airport(const AirportInfo &airport, const LocalAirSample *parked_weather = nullptr);
    void board(AircraftAndHud &aircraft, double ambient_temp_c = 15.0);
    bool park(AircraftAndHud &aircraft, const AirportInfo &airport);
    void save_profile() const;

    const AirportInfo *parked_airport() const;
    const AircraftCareSnapshot &care() const { return session_.profile().care_; }
    bool can_park(const AircraftAndHud &aircraft) const;
    const Location &walker() const { return walker_; }
    const Location &parking_spot() const { return session_.profile().parking_spot_; }
    bool walking() const { return walking_; }
    bool inspecting() const { return inspecting_; }
    bool active_flight() const { return session_.flight_active_; }
    Request take_request();

private:
    const AirportInfo *home_airport() const;
    bool is_full_service_airport(const std::string &id) const;
    enum class Page { World, Logbook, Settings, Controls, Credits };
    enum class WalkStation { Nose = 0, LeftWing, RightWing, Gear, Tail, Door };
    using RoutePoint = FleetRoutePoint;
    void draw_world(AircraftAndHud &aircraft, const PlatformWindow &win,
                    RegionalAtmosphere *reg_atmo, double sim_time_sec);
    void draw_aircraft_picker(AircraftAndHud &aircraft, const PlatformWindow &win);
    void draw_logbook(AircraftAndHud &aircraft);
    void draw_settings(AircraftAndHud &aircraft, int &time_of_day, RegionalAtmosphere *reg_atmo);
    void draw_controls(AircraftAndHud &aircraft);
    void draw_credits(AircraftAndHud &aircraft);
    void draw_update_banner(AircraftAndHud &ui, float x, float y, bool compact);
    void draw_first_flight_tutorial(AircraftAndHud &aircraft);
    void finish_first_flight_tutorial();
    void load_profile();
    void focus_airport(const AirportInfo &airport, float zoom);
    void add_point(RoutePoint point);
    float distance_to_plane() const;
    WalkStation nearest_walk_station(float &out_dist_m) const;
    const PassportStamp *find_stamp(const std::string &id) const;

    void read_pointer(const PlatformWindow &win);
    bool button(AircraftAndHud &ui, PixelRect area, const char *label, bool enabled = true, bool selected = false);
    bool contains(PixelRect area) const;
    void label(AircraftAndHud &ui, float x, float y, float size, const char *text, bool muted = false);
    void panel(AircraftAndHud &ui, PixelRect area);
    void draw_globe(const RegionalAtmosphere *atmosphere, const std::shared_ptr<const WeatherMapGrid> &forecast,
                    double sim_time_sec);

    const PackReader *pack_ = nullptr;
    GLuint backdrop_ = 0, land_ = 0, bounds_ = 0, vao_ = 0, font_ = 0, relief_ = 0;
    struct MapTexture {
        GLuint id = 0;
        int width = 0, height = 0;
        void upload(const WeatherMapGrid &grid);
    };
    MapTexture map_weather_, local_map_weather_;
    uint64_t map_generation_ = 0;
    std::shared_ptr<const WeatherMapGrid> displayed_forecast_;
    int forecast_lead_ = -1;
    GLint globe_uniform_ = -1, region_count_uniform_ = -1, aspect_uniform_ = -1;
    GLint wx_geo_uniform_ = -1, wx_local_geo_uniform_ = -1, wx_local_span_uniform_ = -1;
    GLint wx_wind_uniform_ = -1, wx_cloud_rain_uniform_ = -1, wx_time_uniform_ = -1;
    int region_count_ = 0;
    Page page_ = Page::World;
    Request request_ = Request::None;
    Vec2 pointer_{};
    bool click_ = false;
    bool map_dragging_ = false;
    double globe_lat_ = 42.5, globe_lon_ = 0.48;
    float globe_zoom_ = 1.0f;
    int airport_page_ = 0, place_page_ = 0, route_page_ = 0, passport_page_ = 0;
    std::string selected_id_;
    std::string selected_place_id_;
    bool show_places_ = false;
    AircraftSession session_;
    const std::vector<AircraftPackage> *aircraft_choices_ = nullptr;
    size_t aircraft_choice_ = 0;
    bool aircraft_picker_open_ = false;
    std::string requested_aircraft_;
    std::string aircraft_load_error_;
    int model_history_page_ = 0;
    bool show_outlook_ = false;
    bool wind_overlay_ = true;
    bool cloud_rain_overlay_ = false;
    bool add_waypoint_ = false;
    bool walking_ = false, inspecting_ = false;
    WalkStation active_station_ = WalkStation::Door;
    bool walk_checked_[6] = {};
    bool tutorial_open_ = false;
    bool first_flight_open_ = false;
    bool first_flight_completed_ = false;
    int first_flight_step_ = 0;
    std::filesystem::path first_flight_state_file_;
    bool kneeboard_open_ = false;
    int kneeboard_tab_ = 0; // 0=Engine & Lights, 1=Avionics & AP, 2=Breakers
    bool replay_available_ = false;
    UpdateNotice update_notice_{};
    bool update_dismissed_ = false;
    Location walker_{};
    std::string status_;
    std::string walk_notice_;
};

} // namespace nsim
