// Uebernahme der config.json der CleverCoffee-Firmware.
#pragma once

#include "app_config.h"

#include <cstddef>
#include <string>
#include <vector>

namespace silvia {

struct LegacyImport {
    AppConfig config;             // auth.hash bleibt leer, das Passwort steht in authPassword
    std::string authPassword;
    std::vector<std::string> notes;
};

/// false = Datei unlesbar. `out.config` enthaelt dann Standardwerte und hw.confirmed == false.
bool importLegacy(const char* text, size_t length, LegacyImport& out);

} // namespace silvia
