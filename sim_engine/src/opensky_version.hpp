#pragma once

// Single source of truth for the release version. CMakeLists.txt parses this
// string for project(VERSION ...) and the update checker compares it with the
// latest GitHub release tag.
#define OPENSKY_VERSION_STRING "0.3.7.1"
