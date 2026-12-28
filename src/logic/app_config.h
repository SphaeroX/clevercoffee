// Alles, was dauerhaft gespeichert wird: Maschineneinstellungen plus Netzwerkname, Zugang, Display.
#pragma once

#include "core/types.h"

#include <cstdint>

namespace silvia {

enum class DisplayType : uint8_t { Sh1106 = 0, Ssd1306 = 1 };

struct Auth {
    bool enabled = false;
    char username[33] = "";
    uint8_t salt[16] = {};
    uint8_t hash[32] = {};   // SHA-256(salt || Passwort)
};

struct AppConfig {
    Settings machine;
    char hostname[33] = "silvia";
    bool displayEnabled = true;
    DisplayType display = DisplayType::Sh1106;
    Auth auth;
};

/// Kleinbuchstaben, Ziffern und Bindestrich, 1..32 Zeichen, kein Bindestrich am Rand.
bool validHostname(const char* name);
/// Hoechste einstellbare Dampftemperatur; der DS18B20 misst nur bis 125 degC.
float maxSteamTemp(SensorType sensor);

} // namespace silvia
