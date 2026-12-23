#include "core/group.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace silvia {

namespace {
constexpr float kGroupToBoilerCapacity = 0.35f;
} // namespace

void GroupModel::init(float boilerC, float ambientC, float groupC) {
    started_ = true;
    if (std::isfinite(groupC)) {
        temp_ = groupC;
        return;
    }
    // Nach einem Neustart mit warmem Boiler ist die Gruppe unbekannt: vorsichtig kuehler annehmen.
    temp_ = boilerC < 40 ? boilerC : ambientC + 0.6f * (boilerC - ambientC);
}

void GroupModel::update(float boilerC, float tauMin, bool waterFlowing, float dtS) {
    constexpr float kFlowTauS = 90;
    const float tauS = waterFlowing ? std::min(tauMin * 60, kFlowTauS) : tauMin * 60;
    temp_ += (boilerC - temp_) * dtS / (tauS + dtS);
}

float groupAfterPause(const Warmth& last, float boilerC, const PlantModel& plant, float tauMin) {
    constexpr float kStepS = 10;
    constexpr int kMaxSteps = 24 * 360;        // ein Tag
    constexpr float kGroupLoss = 4e-4f;        // 1/s; eher zu viel, damit "Bereit" nie zu frueh kommt
    const bool usable = last.boilerC > 0 && last.boilerC < 170 && last.groupC > 0 && last.groupC < 170;
    if (!usable) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    const float exchange = kStepS / (tauMin * 60);
    float boiler = last.boilerC;
    float group = last.groupC;
    for (int i = 0; i < kMaxSteps && boiler > boilerC; ++i) {
        const float flow = (boiler - group) * exchange;
        boiler -= plant.loss * (boiler - plant.ambient) * kStepS + kGroupToBoilerCapacity * flow;
        group += flow - kGroupLoss * (group - plant.ambient) * kStepS;
    }
    return group;
}

float holdPower(const PlantModel& plant, float boilerC, float groupGapC, float tauMin) {
    const float loss = plant.loss * (boilerC - plant.ambient);
    const float group = kGroupToBoilerCapacity * std::max(groupGapC, 0.0f) / (tauMin * 60);
    return std::clamp((loss + group) / plant.gain, 0.0f, 60.0f);
}

} // namespace silvia
