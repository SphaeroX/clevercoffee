// Gemeinsame Schnittstelle der beiden Sensortreiber.
#pragma once

#include "driver/gpio.h"

#include <cstdint>
#include <optional>

namespace silvia::sensor {

struct Driver {
    /// Messbereich, darueber hinaus gilt ein Wert als Fehler.
    float minC;
    float maxC;
    /// So lange darf der letzte gueltige Wert verwendet werden.
    uint32_t maxAgeMs;
    bool rejectPowerOn85;
    void (*begin)(gpio_num_t pin);
    /// Wartet auf die naechste Messung (hoechstens etwa eine Sekunde).
    std::optional<float> (*measure)();
};

extern const Driver kTsic306;
extern const Driver kDs18b20;

} // namespace silvia::sensor
