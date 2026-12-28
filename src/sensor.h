// Temperatursensor: eigene Task, liefert nur geprueften, frischen Messwert.
#pragma once

#include "core/types.h"

namespace silvia::sensor {

void begin(SensorType type);

struct Sample {
    bool valid = false;
    float celsius = 0;
};
Sample read();

} // namespace silvia::sensor
