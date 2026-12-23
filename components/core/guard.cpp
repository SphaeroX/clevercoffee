#include "core/guard.h"

#include <algorithm>

namespace silvia {

namespace {
constexpr float kFullPowerPct = 90;
constexpr float kFullPowerLimitS = 15 * 60;

constexpr float kNoHeatFromPct = 40;       // darunter kann es reine Halteleistung sein
constexpr float kNoHeatLimitS = 90;
constexpr float kNoHeatSteamLimitS = 240;  // Dampfentnahme kann die volle Leistung aufbrauchen
constexpr float kDrawSlope = -0.2f;        // so schnell kuehlt der Boiler nur durch Wasserentnahme
// Bewusst kurz: Rutscht der Sensor vom Boiler, faellt der Messwert genauso steil, und es wird voll geheizt.
// Preis: Wer etwa 3 min ohne Pause Heisswasser zapft, loest NoHeat aus.
constexpr float kDrawHoldS = 60;

constexpr float kStuckSettleS = 30;        // Restwaerme und Sensorverzug nach dem Abschalten
constexpr float kStuckRiseK = 5;
constexpr float kStuckSlope = 0.1f;
} // namespace

void Guard::reset() {
    *this = Guard{};
}

Fault Guard::update(const Input& in) {
    if (!in.tempValid) {
        invalidS_ += in.dtS;
        return invalidS_ >= kSensorTimeoutS ? Fault::Sensor : Fault::None;
    }
    invalidS_ = 0;
    if (in.rawC > kOverTempC) {
        return Fault::OverTemp;
    }
    slope_ += (in.slope - slope_) * in.dtS / (3 + in.dtS);

    fullPowerS_ = in.heaterPct >= kFullPowerPct ? fullPowerS_ + in.dtS : std::max(fullPowerS_ - in.dtS, 0.0f);
    drawHoldS_ = in.waterFlowing || slope_ < kDrawSlope ? kDrawHoldS : std::max(drawHoldS_ - in.dtS, 0.0f);

    if (heaterStuckOn(in)) {
        return Fault::HeaterStuck;
    }
    if (heaterDead(in)) {
        return Fault::NoHeat;
    }
    return fullPowerS_ >= kFullPowerLimitS ? Fault::HeatTimeout : Fault::None;
}

bool Guard::heaterDead(const Input& in) {
    if (wasSteaming_ && !in.steaming) {
        noHeatS_ = 0; // unter der grosszuegigeren Dampfgrenze gezaehlt
    }
    wasSteaming_ = in.steaming;
    if (slope_ > 0.03f + 0.0007f * in.heaterPct) {
        noHeatS_ = std::max(noHeatS_ - 4 * in.dtS, 0.0f);
    } else if (in.heaterPct >= kNoHeatFromPct && drawHoldS_ <= 0) {
        noHeatS_ += in.heaterPct / 100 * in.dtS;
    } else if (in.heaterPct < kNoHeatFromPct) {
        noHeatS_ = std::max(noHeatS_ - 0.2f * in.dtS, 0.0f);
    }
    return noHeatS_ >= (in.steaming ? kNoHeatSteamLimitS : kNoHeatLimitS);
}

bool Guard::heaterStuckOn(const Input& in) {
    if (in.heaterPct > 0 || in.waterFlowing || slope_ < kDrawSlope) {
        offS_ = 0;
        return false;
    }
    offS_ += in.dtS;
    if (offS_ < kStuckSettleS) {
        offMinC_ = in.rawC;
        return false;
    }
    offMinC_ = std::min(offMinC_, in.rawC);
    return in.rawC >= offMinC_ + kStuckRiseK && slope_ > kStuckSlope;
}

} // namespace silvia
