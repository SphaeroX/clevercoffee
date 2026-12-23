#include "sensor_codec.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {

constexpr int kConsistentReadings = 3;
constexpr float kStepNoiseC = 1.5f;
constexpr float kMaxSlopeCps = 10.0f;

std::optional<uint8_t> zacByte(const uint16_t* lowUs) {
    const uint32_t strobe = lowUs[0];
    if (strobe < 35 || strobe > 100) return std::nullopt;   // Soll 62,5 us, Toleranz des Sensortakts
    uint8_t value = 0;
    int ones = 0;
    for (int i = 1; i <= 9; ++i) {
        const uint32_t percent = lowUs[i] * 100u / strobe;
        const bool one = percent >= 25 && percent <= 80;
        const bool zero = percent >= 120 && percent <= 180;
        if (one == zero) return std::nullopt;
        ones += one;
        if (i <= 8) value = static_cast<uint8_t>(value << 1 | one);
    }
    if (ones % 2) return std::nullopt;
    return value;
}

} // namespace

std::optional<float> decodeTsic306(const uint16_t* lowUs, size_t count) {
    if (count != kZacPulses) return std::nullopt;
    const auto high = zacByte(lowUs);
    const auto low = zacByte(lowUs + kZacPulses / 2);
    if (!high || !low || *high > 7) return std::nullopt;
    const int raw = *high << 8 | *low;
    return static_cast<float>(raw) * 200.0f / 2047.0f - 50.0f;
}

uint8_t crc8Maxim(const uint8_t* data, size_t size) {
    uint8_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) crc = static_cast<uint8_t>(crc & 1 ? crc >> 1 ^ 0x8C : crc >> 1);
    }
    return crc;
}

std::optional<float> decodeDs18b20(const uint8_t scratchpad[9]) {
    // Ein kurzgeschlossener Bus liefert lauter Nullen, deren CRC stimmt; Bits 0..4 der Konfiguration sind immer 1.
    if ((scratchpad[4] & 0x9F) != 0x1F || crc8Maxim(scratchpad, 8) != scratchpad[8]) return std::nullopt;
    if (scratchpad[2] != kDsMarkHigh || scratchpad[3] != kDsMarkLow) return std::nullopt;
    const auto raw = static_cast<int16_t>(static_cast<uint16_t>(scratchpad[1]) << 8 | scratchpad[0]);
    return static_cast<float>(raw) / 16.0f;
}

bool SampleFilter::plausibleStep(float from, float to, uint32_t elapsedMs) {
    const float seconds = static_cast<float>(std::min<uint32_t>(elapsedMs, 1000)) / 1000.0f;
    return std::fabs(to - from) <= kStepNoiseC + kMaxSlopeCps * seconds;
}

bool SampleFilter::accept(float celsius, uint32_t nowMs) {
    if (!std::isfinite(celsius) || celsius < min_ || celsius > max_) {
        candidates_ = 0;
        return false;
    }
    if (locked_ && plausibleStep(last_, celsius, nowMs - lastMs_)) {
        last_ = celsius;
        lastMs_ = nowMs;
        candidates_ = 0;
        return true;
    }
    // 85,0 ist der Einschaltwert des DS18B20 und zaehlt nicht als Bestaetigung.
    if (reject85_ && celsius == 85.0f) return false;

    const bool consistent = candidates_ > 0 && plausibleStep(candidate_, celsius, nowMs - candidateMs_);
    candidates_ = consistent ? candidates_ + 1 : 1;
    candidate_ = celsius;
    candidateMs_ = nowMs;
    if (candidates_ < kConsistentReadings) return false;
    locked_ = true;
    last_ = celsius;
    lastMs_ = nowMs;
    candidates_ = 0;
    return true;
}

void SampleFilter::reset() {
    locked_ = false;
    candidates_ = 0;
}

} // namespace silvia
