#include "core/warmup.h"

#include "core/group.h"

namespace silvia {

namespace {
constexpr float kAimK = 1.0f;          // Ziel beim Loslassen, mit Reserve zu kGroupReadyK
constexpr float kShortK = 3;           // so viel duerfte am Ende fehlen; mehr heisst, dass Wasser entnommen wurde
constexpr float kRechargeK = 6;        // im Betrieb erst ab hier noch einmal ueberheizen
constexpr float kStepS = 10;
constexpr float kLimitS = 3600;

float missing(const Warmth& now, float setC, const PlantModel& plant) {
    return groupRestC(setC, plant.ambient) - now.groupC;
}

void holdBoiler(Warmth& now, const PlantModel& plant, float dtS) {
    stepHeat(now, plant, holdPower(plant, now.boilerC, groupRestC(now.boilerC, plant.ambient) - now.groupC), dtS);
}

/// Reicht die Waerme im Boiler, wenn die Heizung jetzt ausgeht?
bool enough(Warmth now, float setC, const PlantModel& plant, float coastS, float aimK = kAimK) {
    holdBoiler(now, plant, coastS);
    for (float t = 0; now.boilerC > setC && t < kLimitS; t += kStepS) {
        stepHeat(now, plant, 0, kStepS);
    }
    return missing(now, setC, plant) <= aimK;
}
} // namespace

void Warmup::begin(const Warmth& now, float setC, const PlantModel& plant, bool groupKnown) {
    // Ist die Gruppe nur geraten, wird nicht ueberheizt: Sie koennte laengst warm sein.
    const bool cold = groupKnown && missing(now, setC, plant) > kGroupReadyK;
    stage_ = cold ? Stage::Charge : Stage::Hold;
}

void Warmup::update(const Warmth& now, float setC, const PlantModel& plant, bool groupKnown, float coastS, bool settled) {
    if (stage_ == Stage::Hold && groupKnown && missing(now, setC, plant) > kRechargeK) {
        stage_ = Stage::Charge;
    }
    if (stage_ == Stage::Charge && enough(now, setC, plant, coastS)) {
        stage_ = Stage::Release;
    }
    if (stage_ == Stage::Release && !settled) {
        return;
    }
    if (stage_ == Stage::Release && !enough(now, setC, plant, 0, kShortK)) {
        stage_ = Stage::Charge;
    }
    if (stage_ == Stage::Release && now.boilerC <= setC) {
        stage_ = Stage::Hold;
    }
}

float warmupTimeS(Warmth now, Warmup::Stage stage, float setC, const PlantModel& plant) {
    float t = 0;
    for (; stage == Warmup::Stage::Charge && t < kLimitS && !enough(now, setC, plant, 0); t += kStepS) {
        if (now.boilerC < kWarmupMaxC) {
            stepHeat(now, plant, 100, kStepS);
        } else {
            holdBoiler(now, plant, kStepS);
        }
    }
    for (; now.boilerC > setC && t < kLimitS; t += kStepS) {
        stepHeat(now, plant, 0, kStepS);
    }
    for (; now.boilerC < setC && t < kLimitS; t += 1) {
        stepHeat(now, plant, 100, 1);
    }
    for (; missing(now, setC, plant) > kGroupReadyK && t < kLimitS; t += kStepS) {
        now.boilerC = setC;
        stepHeat(now, plant, 0, kStepS);
    }
    return t;
}

} // namespace silvia
