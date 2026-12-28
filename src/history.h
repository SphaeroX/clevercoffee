// Verlauf der letzten 30 Minuten im RAM.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace silvia::history {

constexpr int kIntervalS = 2;
constexpr size_t kPoints = 900;

/// In jedem Regelschritt aufrufen; speichert alle zwei Sekunden einen Punkt mit der mittleren Leistung.
void add(std::optional<float> tempC, float setC, float powerPct);

struct Point {
    static constexpr int16_t kNoTemp = INT16_MIN;
    int16_t centiTemp;
    int16_t centiSet;
    uint8_t halfPower;   // 0,5 %
};
struct Snapshot {
    std::unique_ptr<Point[]> points;   // aeltester zuerst
    size_t count = 0;
};
Snapshot snapshot();

} // namespace silvia::history
