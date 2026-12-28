// Dauerhafter Speicher im NVS. Schreibt entprellt aus einer eigenen Task niedriger Prioritaet.
#pragma once

#include "logic/app_config.h"

#include <string>
#include <vector>

namespace silvia::store {

struct Boot {
    AppConfig config;
    std::vector<std::string> notes;
    Warmth warmth;   // Stand kurz vor dem letzten Ausschalten, sonst NaN
};

/// Oeffnet NVS, laedt Einstellungen und Bezuege. Ohne gespeicherte Einstellungen
/// wird einmalig die config.json der alten Firmware uebernommen.
Boot load();
void begin();

/// Nicht blockierend, aus jeder Task.
void configChanged();
void shotsChanged();

/// Schreibt Ausstehendes sofort (vor einem Neustart).
void flush();
/// Schreibt nur die Einstellungen sofort; false, wenn sie nicht im Flash angekommen sind.
bool flushConfig();
/// false, solange der letzte Schreibversuch fehlgeschlagen ist.
bool healthy();

} // namespace silvia::store
