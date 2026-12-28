// Einstellungen als JSON: fuer /api/settings und fuer den Speicher im NVS.
#pragma once

#include "app_config.h"

#include <cstddef>
#include <string>

struct cJSON;

namespace silvia {

/// Antwort auf GET /api/settings.
std::string settingsJson(const AppConfig& config);
/// Dasselbe mit "restarting":true, wenn die Maschine danach von selbst neu startet.
std::string restartingJson(const AppConfig& config);
/// Speicherformat: wie oben, zusaetzlich gemerkte Waage, letzter Zustand, Display und Zugang.
std::string storedJson(const AppConfig& config);

/// Liest das Speicherformat. Fehlende Felder behalten den Standardwert, ungueltige werden begrenzt.
bool parseStored(const char* text, size_t length, AppConfig& config);

/// Prueft ein Teilobjekt vollstaendig und uebernimmt es nur, wenn alles gueltig ist.
/// Sonst bleibt `config` unveraendert und `error` enthaelt den Grund auf Deutsch.
bool applyPatch(const char* text, size_t length, AppConfig& config, std::string& error);

/// false, wenn sich die Verdrahtung unterscheidet und die Aenderung einen Neustart braucht.
bool sameHardware(const HardwareConfig& a, const HardwareConfig& b);

/// cJSON_Parse mit begrenzter Verschachtelung (der Parser arbeitet rekursiv). nullptr bei Fehler.
cJSON* parseJson(const char* text, size_t length);

} // namespace silvia
