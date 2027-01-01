// language: C++17 / ObjC++, file: config_json.hpp
#pragma once

#include <string>

#include "config.hpp"

namespace kipas {

// Reads the JSON at `path`. On a missing file, writes the built-in template and returns false.
bool load_config(const std::string& path, Config* out);
bool save_config(const std::string& path, const Config& cfg);

// Documents/kipas_cheat.json — user-editable through the Files app once UIFileSharingEnabled
// is set in the app's Info.plist (tools/inject.py does that).
std::string default_config_path();

}  // namespace kipas
