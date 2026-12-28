#include "core/heatup.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kColdStartK = 40;
constexpr float kCoastMin = 2;
constexpr float kCoastMax = 40;
constexpr float kCoastTimeoutS = 45;
constexpr float kLearnTimeoutS = 90;
constexpr float kEarlyGain = 1.2f;     // anfangs heizt der Boiler allein, ohne Verluste an die Gruppe
} // namespace

void HeatUp::begin(float tempC, float setC) {
    const float gap = setC - tempC;
    phase_ = needed(tempC, setC) ? Phase::Full : Phase::Done;
    learning_ = gap >= kColdStartK;
    learned_ = false;
    startC_ = tempC;
    heatedS_ = 0;
    sinceCutS_ = 0;
}

void HeatUp::coast(float tempC, float setC) {
    begin(tempC, setC);
    learning_ = false;
    phase_ = Phase::Coast;
}

float HeatUp::step(const Input& in) {
    if (phase_ == Phase::Full) {
        // Bei kurzem Nachheizen zeigt der Sensor die Steigung noch nicht; dann zaehlt die Waerme, die schon
        // im Boiler steckt, aber noch nicht gemessen ist.
        const float unseen = 100 * in.gain * std::min(kEarlyGain * heatedS_, in.delayS) - std::max(in.tempC - startC_, 0.0f);
        heatedS_ += in.dtS;
        if (in.tempC + std::max(in.slope * in.coastS, unseen) < in.setC) {
            return 100;
        }
        phase_ = Phase::Coast;
        sinceCutS_ = 0;
        setAtCut_ = in.setC;
        slopeAtCut_ = in.slope;
        coastAtCut_ = in.coastS;
        peak_ = in.tempC;
    }

    sinceCutS_ += in.dtS;
    watchPeak(in);
    if (phase_ == Phase::Coast) {
        const bool flat = sinceCutS_ > in.coastS && in.slope < 0.03f;
        if (flat || in.tempC > in.setC + 0.3f || sinceCutS_ > kCoastTimeoutS) {
            phase_ = Phase::Done;
        }
    }
    return in.holdPct;
}

void HeatUp::watchPeak(const Input& in) {
    if (!learning_) {
        return;
    }
    if (std::fabs(in.setC - setAtCut_) > 1 || slopeAtCut_ < 0.1f || sinceCutS_ > kLearnTimeoutS) {
        learning_ = false;
        return;
    }
    peak_ = std::max(peak_, in.tempC);
    if (sinceCutS_ > 5 && in.slope < 0.03f) {
        learning_ = false;
        learned_ = true;
        const float correction = 0.6f * (peak_ - setAtCut_) / slopeAtCut_;
        newCoast_ = std::clamp(coastAtCut_ + std::clamp(correction, -2.0f, 2.0f), kCoastMin, kCoastMax);
    }
}

bool HeatUp::takeLearned(float& coastS) {
    if (!learned_) {
        return false;
    }
    learned_ = false;
    coastS = newCoast_;
    return true;
}

} // namespace silvia
