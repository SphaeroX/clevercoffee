#include "history.h"

#include "core/machine.h"

#include "freertos/FreeRTOS.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace silvia::history {

namespace {

constexpr int kStepsPerPoint = kIntervalS * 1000 / static_cast<int>(kStepMs);

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
Point s_ring[kPoints];
size_t s_next = 0;
size_t s_count = 0;

int s_steps = 0;
float s_powerSum = 0;

int16_t centi(float value) {
    return static_cast<int16_t>(std::lround(std::clamp(value, -300.0f, 300.0f) * 100));
}

} // namespace

void add(std::optional<float> tempC, float setC, float powerPct) {
    s_powerSum += powerPct;
    if (++s_steps < kStepsPerPoint) return;
    const float power = std::clamp(s_powerSum / static_cast<float>(s_steps), 0.0f, 100.0f);
    const Point point{
        .centiTemp = tempC && std::isfinite(*tempC) ? centi(*tempC) : Point::kNoTemp,
        .centiSet = std::isfinite(setC) ? centi(setC) : int16_t{0},
        .halfPower = static_cast<uint8_t>(std::lround(power * 2)),
    };
    s_steps = 0;
    s_powerSum = 0;

    taskENTER_CRITICAL(&s_lock);
    s_ring[s_next] = point;
    s_next = (s_next + 1) % kPoints;
    s_count = std::min(s_count + 1, kPoints);
    taskEXIT_CRITICAL(&s_lock);
}

Snapshot snapshot() {
    Snapshot out;
    out.points.reset(new (std::nothrow) Point[kPoints]);
    if (!out.points) return out;
    taskENTER_CRITICAL(&s_lock);
    out.count = s_count;
    const size_t first = (s_next + kPoints - s_count) % kPoints;
    const size_t tail = std::min(s_count, kPoints - first);
    std::copy_n(s_ring + first, tail, out.points.get());
    std::copy_n(s_ring, s_count - tail, out.points.get() + tail);
    taskEXIT_CRITICAL(&s_lock);
    return out;
}

} // namespace silvia::history
