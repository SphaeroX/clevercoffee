// Einzige Stelle, die SSR, Pumpe und Ventil schaltet.
#pragma once

#include "core/types.h"

namespace silvia::outputs {

/// Schreibt erst den Aus-Pegel, dann werden die Pins Ausgang. Ohne hw.confirmed bleiben sie hochohmig.
/// Startet den 10-ms-Ausgabetakt mit Totmann.
void begin(const HardwareConfig& hw);

/// Neuer Sollzustand aus der Regeltask; verfaellt nach kDeadmanMs.
void set(const Outputs& wanted, LampMode lamp);

/// Alles aus, set() wird bis unlock() ignoriert. Kehrt zurueck, wenn die Pins aus sind.
void lockOff();
void unlock();

} // namespace silvia::outputs
