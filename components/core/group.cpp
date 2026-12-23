#include "core/group.h"

#include <algorithm>

namespace silvia {

void GroupModel::init(float boilerC, float ambientC) {
    started_ = true;
    // Nach einem Neustart mit warmem Boiler ist die Gruppe unbekannt: vorsichtig kuehler annehmen.
    temp_ = boilerC < 40 ? boilerC : ambientC + 0.6f * (boilerC - ambientC);
}

void GroupModel::update(float boilerC, float tauMin, bool waterFlowing, float dtS) {
    constexpr float kFlowTauS = 90;
    const float tauS = waterFlowing ? std::min(tauMin * 60, kFlowTauS) : tauMin * 60;
    temp_ += (boilerC - temp_) * dtS / (tauS + dtS);
}

float holdPower(const PlantModel& plant, float boilerC, float groupGapC, float tauMin) {
    constexpr float kGroupToBoilerCapacity = 0.35f;
    const float loss = plant.loss * (boilerC - plant.ambient);
    const float group = kGroupToBoilerCapacity * std::max(groupGapC, 0.0f) / (tauMin * 60);
    return std::clamp((loss + group) / plant.gain, 0.0f, 60.0f);
}

} // namespace silvia
