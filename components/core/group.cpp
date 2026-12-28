#include "core/group.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace silvia {

namespace {
// Feste Werte der Silvia-Gruppe (Messing, direkt am Boiler verschraubt). Herleitung: docs/ARCHITEKTUR.md.
constexpr float kTauS = 600;        // Zeitkonstante der Gruppe
constexpr float kLossShare = 0.17f; // Abstand zum Boiler in Ruhe, als Anteil von (Boiler - Umgebung)
constexpr float kToBoiler = 0.6f;   // Waermekapazitaet der Gruppe, bezogen auf den Boiler
constexpr float kColdC = 40;        // darunter ist die ganze Maschine etwa gleich warm
constexpr float kFlowTauS = 150;    // Wasser heizt die Gruppe viel schneller
// Beim Autotune kuehlen Boiler und Gruppe gemeinsam ab, darum faellt der gemessene Verlust zu klein aus.
constexpr float kLossFactor = 1.15f;
} // namespace

float groupRestC(float boilerC, float ambientC) {
    return boilerC - kLossShare * (boilerC - ambientC);
}

void GroupModel::init(float boilerC, float ambientC, float groupC) {
    started_ = true;
    known_ = std::isfinite(groupC) || boilerC < kColdC;
    if (std::isfinite(groupC)) {
        temp_ = groupC;
        return;
    }
    // Nach einem Neustart mit warmem Boiler ist die Gruppe unbekannt: vorsichtig kuehler annehmen.
    temp_ = boilerC < kColdC ? boilerC : ambientC + 0.7f * (boilerC - ambientC);
}

void GroupModel::update(float boilerC, float ambientC, bool waterFlowing, float dtS) {
    const float tauS = waterFlowing ? kFlowTauS : kTauS;
    temp_ += (groupRestC(boilerC, ambientC) - temp_) * dtS / (tauS + dtS);
    if (!known_) {
        ageS_ += dtS;
        known_ = boilerC < kColdC || ageS_ > 3 * kTauS;
    }
}

void stepHeat(Warmth& now, const PlantModel& plant, float heaterPct, float dtS) {
    const float intoGroup = (groupRestC(now.boilerC, plant.ambient) - now.groupC) * dtS / kTauS;
    // plant.loss ist bei warmer Gruppe gemessen und enthaelt deren Abstrahlung schon.
    now.boilerC += (plant.gain * heaterPct - kLossFactor * plant.loss * (now.boilerC - plant.ambient)) * dtS - kToBoiler * intoGroup;
    now.groupC += intoGroup;
}

float groupAfterPause(const Warmth& last, float boilerC, const PlantModel& plant) {
    constexpr float kStepS = 10;
    constexpr int kMaxSteps = 24 * 360;        // ein Tag
    const bool usable = last.boilerC > 0 && last.boilerC < 170 && last.groupC > 0 && last.groupC < 170;
    if (!usable) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    Warmth now = last;
    for (int i = 0; i < kMaxSteps && now.boilerC > boilerC; ++i) {
        stepHeat(now, plant, 0, kStepS);
    }
    return now.groupC;
}

float holdPower(const PlantModel& plant, float boilerC, float groupMissingK) {
    const float loss = plant.loss * (boilerC - plant.ambient);
    return std::clamp((loss + kToBoiler * groupMissingK / kTauS) / plant.gain, 0.0f, 60.0f);
}

} // namespace silvia
