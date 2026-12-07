CXX      := g++
CC       := gcc
CMAKE    ?= cmake
PORTABLE ?= 0
PLAYER_PACKAGE ?= 0
ifeq ($(PORTABLE),1)
CPU_TUNE := -mtune=generic
HOST_SIMD_FLAGS :=
else
CPU_TUNE := -mtune=native
# The target Renoir CPU supports AVX2/FMA. Enable those lanes when the build host
# supports them; older x86 hosts keep the compiler's portable baseline path.
HOST_SIMD_FLAGS := $(shell uname -m 2>/dev/null | grep -Eq 'x86_64|amd64' && grep -qm1 '\<avx2\>' /proc/cpuinfo 2>/dev/null && echo '-mavx2 -mfma')
endif
CXXFLAGS := -std=c++20 -O3 $(CPU_TUNE) -fno-math-errno -Wall -Wextra -Wno-unused-parameter -Ithird_party -I../engine/src -isystem ../engine/thirdparty/jsbsim/src -I../protocol
CFLAGS   := -O3 $(CPU_TUNE) -fno-math-errno -Ithird_party
CXXFLAGS += $(HOST_SIMD_FLAGS) -ffp-contract=fast -fopenmp-simd
CFLAGS   += $(HOST_SIMD_FLAGS)
ifeq ($(PLAYER_PACKAGE),1)
CXXFLAGS += -DOPENSKY_PLAYER_PACKAGE=1
endif
LDFLAGS  := -L../game/bin -Wl,-rpath,'$$ORIGIN/../game/bin' -lJSBSim -lX11 -ldl -lpthread -lm

JSBSIM_ROOT := ../engine/thirdparty/jsbsim
JSBSIM_BUILD := .build/jsbsim
JSBSIM_SONAME := ../game/bin/libJSBSim.so.1
JSBSIM_LIB := ../game/bin/libJSBSim.so
JSBSIM_INPUTS := $(shell find $(JSBSIM_ROOT)/src -type f) $(JSBSIM_ROOT)/CMakeLists.txt $(JSBSIM_ROOT)/JSBSimConfig.cmake.in

SRCS := \
	src/gl_loader.cpp \
	src/flight_profiler.cpp \
	src/platform_io.cpp \
	src/platform_window.cpp \
	src/pack_reader.cpp \
	src/async_streamer.cpp \
	src/cdlod_terrain.cpp \
	src/volumetric_clouds.cpp \
	src/regional_atmosphere.cpp \
	src/world_objects.cpp \
	src/living_traffic.cpp \
	src/airfield_vegetation.cpp \
	src/ground_vegetation.cpp \
	src/audio_engine.cpp \
	src/aircraft_package.cpp \
	src/aircraft_hud.cpp \
	src/aircraft_flight_control.cpp \
	src/aircraft_avionics.cpp \
	src/aircraft_rain_fx.cpp \
	src/aircraft_renderer.cpp \
	src/cockpit_interaction.cpp \
	src/game_frontend.cpp \
	src/aircraft_session.cpp \
	src/fleet_profile.cpp \
	src/debug_overlays.cpp \
	src/flight_replay.cpp \
	src/runtime_checks.cpp \
	src/update_checker.cpp \
	src/weather_dynamics.cpp \
	src/app_cli.cpp \
	src/sim_app.cpp \
	src/qa_modes.cpp \
	src/promo_capture.cpp \
	src/main.cpp \
	../engine/src/c172_systems.cpp \
	../engine/src/flight_model_jsb.cpp \
	../engine/src/flight_yoke.cpp \
	../engine/src/saitek_panels.cpp \
	../engine/src/opentrack_udp.cpp

CSRCS := third_party/miniz_tinfl.c

THIRDPARTY_CPP := third_party/bc7enc.cpp
OBJS := $(SRCS:.cpp=.o) $(THIRDPARTY_CPP:.cpp=.o) $(CSRCS:.c=.o)
TARGET := OpenSky
DEPS := $(OBJS:.o=.d)

.DEFAULT_GOAL := all
-include $(DEPS)

all: $(TARGET)

$(TARGET): $(OBJS) $(JSBSIM_SONAME) $(JSBSIM_LIB)
	$(CXX) $(OBJS) -o $@ $(LDFLAGS)

# Package the SONAME alongside the game so the executable loads the upstream ABI.
$(JSBSIM_SONAME): $(JSBSIM_INPUTS)
	"$(CMAKE)" -S $(JSBSIM_ROOT) -B $(JSBSIM_BUILD) -DCMAKE_BUILD_TYPE=Release
	"$(CMAKE)" --build $(JSBSIM_BUILD) --target libJSBSim --parallel 6
	mkdir -p ../game/bin
	cp -L $(JSBSIM_BUILD)/src/libJSBSim.so.1 $@.tmp
	mv $@.tmp $@

$(JSBSIM_LIB): $(JSBSIM_SONAME)
	ln -sfn $(notdir $(JSBSIM_SONAME)) $@

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

third_party/%.o: third_party/%.cpp
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

../engine/src/%.o: ../engine/src/%.cpp
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

third_party/%.o: third_party/%.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

clean:
	rm -f $(TARGET) $(JSBSIM_LIB) $(JSBSIM_SONAME) $(OBJS) $(DEPS)

.build/test_flight_and_systems: ../engine/tests/test_flight_and_systems.cpp ../engine/src/flight_model_jsb.cpp ../engine/src/c172_systems.cpp $(JSBSIM_SONAME) $(JSBSIM_LIB)
	mkdir -p .build
	$(CXX) $(CXXFLAGS) ../engine/tests/test_flight_and_systems.cpp ../engine/src/flight_model_jsb.cpp ../engine/src/c172_systems.cpp \
		-o $@ -L../game/bin -Wl,-rpath,'$$ORIGIN/../../game/bin' -lJSBSim

flight-test: .build/test_flight_and_systems
	cd .. && LD_LIBRARY_PATH=game/bin ./sim_engine/.build/test_flight_and_systems

.PHONY: all clean flight-test
