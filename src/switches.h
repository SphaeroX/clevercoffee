// Bruehschalter, Dampfschalter und optionaler Netzschalter, entprellt.
#pragma once

#include "core/types.h"

namespace silvia::switches {

void begin(const HardwareConfig& hw);
/// Vom 10-ms-Ausgabetakt aufgerufen.
void sample();

struct State {
    bool brew = false;
    bool steam = false;
    bool power = false;
};
State take();

} // namespace silvia::switches
