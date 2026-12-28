#include "core/thermal.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kReadyLeaveK = 0.5f;    // zusaetzlich zur eingestellten Toleranz
constexpr float kReadySlope = 0.04f;
constexpr float kReadyDwellS = 10;
constexpr float kReadyLeaveS = 3;
constexpr float kReadyLostK = 1.5f;     // ebenso
constexpr float kGroupLeaveK = 5;
constexpr float kSensorMaxC = 120;     // Rohwert beim Durchwaermen, unter dem Messbereich beider Sensoren
constexpr float kAheadMaxK = 20;
constexpr float kFlattenS = 10;        // nach coastS, bis der Messwert flach ist
constexpr float kSettledSlope = -0.15f;    // K/s; von allein kuehlt der Boiler hoechstens mit 0,05
constexpr float kSteamBandK = 3;
constexpr float kSteamLeaveK = 6;
constexpr float kSteamDrawSlope = -0.05f;  // K/s
constexpr float kSteamDrawMarginK = 1;
constexpr float kRecoverMaxS = 180;
constexpr float kRecoveredK = 0.5f;
constexpr float kRecoveredSlope = 0.02f;   // K/s
} // namespace

Thermal::Thermal(const Settings& settings)
    : settings_(settings), brewPid_(settings.pid), steamPid_(steamGains()) {}

PidGains Thermal::steamGains() const {
    // Dampf braucht Kraft: SIMC-Verstaerkung aus dem Modell, falls hoeher als die eingestellte.
    PidGains g = settings_.pid;
    g.kp = std::max(g.kp, 0.5f / (settings_.plant.gain * settings_.plant.delay));
    return g;
}

float Thermal::holdAt(const PlantModel& plant, float rawC) const {
    return holdPower(plant, rawC, groupRestC(rawC - settings_.sensorOffsetC, plant.ambient) - group_.temp());
}

HeatUp::Input Thermal::heatInput(float setC, float holdPct, float dtS) const {
    return {estimator_.temp(), estimator_.slope(), setC, holdPct, settings_.plant.gain, settings_.coastS, settings_.plant.delay, dtS};
}

float Thermal::boilerNowC() const {
    return brewC() + std::clamp(brewHeat_.ahead(heatInput(0, 0, 0)), -kAheadMaxK, kAheadMaxK);
}

void Thermal::settingsChanged(const Settings& before) {
    if (group_.started()) {
        const float shift = holdAt(before.plant, boilerSetRawC()) - holdAt(settings_.plant, boilerSetRawC());
        if (shift != 0) {
            brewPid_.shiftIntegral(shift);
            learnedIntegral_ += shift;
        }
    }
    brewPid_.setGains(settings_.pid);
    steamPid_.setGains(steamGains());
}

void Thermal::measure(bool valid, float rawC, bool waterFlowing, float dtS) {
    constexpr float kRestartAfterS = 2;
    constexpr float kWarmStartK = 10;
    valid_ = valid;
    if (!valid) {
        invalidS_ += dtS;
        return;
    }
    if (invalidS_ > kRestartAfterS) {
        estimator_.reset();
    }
    invalidS_ = 0;
    estimator_.update(rawC, dtS);
    if (!group_.started()) {
        group_.init(brewC(), settings_.plant.ambient,
                    groupAfterPause(last_, brewC(), settings_.plant));
        startedWarm_ = true;
    }
    startedWarm_ = startedWarm_ && brewC() >= brewSetC() - kWarmStartK;
    // Unter kaltem Wasser sagt die Steigung nichts ueber den Boiler an der Gruppe.
    group_.update(waterFlowing ? brewC() : boilerNowC(), settings_.plant.ambient, waterFlowing, dtS);
}

float Thermal::brewSetC() const {
    return beanTemp(settings_.beans[settings_.activeBean]);
}

float Thermal::boilerSetC() const {
    if (warmup_.stage() != Warmup::Stage::Charge) {
        return brewSetC();
    }
    return std::max(brewSetC(), std::min(kWarmupMaxC, kSensorMaxC - settings_.sensorOffsetC));
}

bool Thermal::sensorSettled() const {
    // Liegt schon der Messwert selbst unter der Bruehtemperatur, ist nichts mehr abzuwarten.
    return brewC() <= brewSetC() || (sinceDrawS_ > settings_.plant.delay && estimator_.slope() > kSettledSlope);
}

void Thermal::planWarmup(bool overheat) {
    const Warmup::Stage before = warmup_.stage();
    const float chargeRawC = boilerSetRawC();
    const bool full = brewHeat_.phase() == HeatUp::Phase::Full;
    if (overheat) {
        // Sonst saehe es nach einem kurzen Nachladen so aus, als waere die Waerme gleich wieder weg.
        const float ahead = std::clamp(brewHeat_.aheadAfterCut(heatInput(0, 0, 0)), -kAheadMaxK, kAheadMaxK);
        warmup_.update({brewC() + ahead, group_.temp()}, brewSetC(), settings_.plant, group_.known(),
                       full ? settings_.coastS + kFlattenS : 0, sensorSettled());
    } else {
        warmup_.stop();
    }
    if (warmup_.stage() == before) {
        return;
    }
    if (warmup_.stage() == Warmup::Stage::Release) {
        // Rollt der Boiler schon auf den Deckel zu, bleibt das der erwartete Hoechstwert; daraus lernt coastS.
        const bool rolling = brewHeat_.phase() == HeatUp::Phase::Coast;
        peakRawC_ = rolling ? chargeRawC : boilerNowC() + settings_.sensorOffsetC;
        if (full) {
            brewHeat_.cut(heatInput(peakRawC_, 0, 0), peakRawC_);
        }
    } else {
        if (warmup_.stage() == Warmup::Stage::Charge && brewHeat_.phase() == HeatUp::Phase::Coast) {
            // Aus dem Ausrollen heraus wird sonst nur mit Halteleistung nachgeladen.
            brewHeat_.begin(estimator_.temp(), boilerSetRawC());
        }
        // Das Ziel hat sich mitten im Aufheizen geaendert: Daraus laesst sich der Vorhalt nicht lernen.
        brewHeat_.disturb();
        brewPid_.reset(boilerSetRawC(), learnedIntegral_);
    }
}

void Thermal::enterBrew(bool fromStandby) {
    clearReady();
    recoverS_ = 0;
    warmup_.begin({brewC(), group_.temp()}, brewSetC(), settings_.plant, group_.known());
    if (!settings_.overheat) {
        warmup_.stop();
    }
    brewHeat_.begin(estimator_.temp(), boilerSetRawC());
    if (!fromStandby) {
        brewHeat_.disturb();
    }
    brewPid_.reset(boilerSetRawC(), learnedIntegral_);
}

float Thermal::brew(bool drawing, bool pumping, bool overheat, float dtS) {
    sinceDrawS_ = drawing ? 0 : std::min(sinceDrawS_ + dtS, 1e6f);
    if (!drawing) {
        planWarmup(overheat && settings_.overheat);
    }
    // Im Bezug zaehlt nur die Bruehtemperatur.
    const bool release = !drawing && warmup_.stage() == Warmup::Stage::Release;
    const float set = drawing ? brewSetC() + settings_.sensorOffsetC : release ? peakRawC_ : boilerSetRawC();
    const float temp = estimator_.temp();
    const float slope = estimator_.slope();
    const float hold = holdAt(settings_.plant, set);
    terms_ = {};

    if (drawing || slope < -0.05f) {
        brewHeat_.disturb();
    }
    if (!release && !heatingUp() && brewHeat_.needed(temp, set)) {
        brewHeat_.begin(temp, set);
        brewHeat_.disturb();
    }

    // Kaltes Wasser ist kein dauerhafter Bedarf: Der I-Anteil ruht, bis sich die Temperatur wieder gefangen hat.
    recoverS_ = drawing ? kRecoverMaxS : std::max(recoverS_ - dtS, 0.0f);
    if (recoverS_ < kRecoverMaxS - settings_.plant.delay && std::fabs(set - temp) < kRecoveredK && std::fabs(slope) < kRecoveredSlope) {
        recoverS_ = 0;
    }
    const bool settled = recoverS_ <= 0;

    const bool byHeatUp = heatingUp();
    const float coast = std::clamp(hold + learnedIntegral_, 0.0f, 100.0f);
    float out = brewHeat_.step(heatInput(set, coast, dtS));
    if (byHeatUp) {
        terms_.ff = out;
        if (!heatingUp()) {
            brewPid_.reset(set, learnedIntegral_);
        }
    } else if (release) {
        return 0; // der Ueberschuss im Boiler heizt die Gruppe
    } else {
        out = brewPid_.step(set, temp, slope, hold, dtS, settled);
        terms_ = brewPid_.terms();
        if (ready_ && settled) {
            learnedIntegral_ += (terms_.i - learnedIntegral_) * dtS / 60;
        }
    }

    if (pumping) {
        const float boost = brewHeat_.phase() == HeatUp::Phase::Full ? 0 : settings_.brewBoostPct;
        out = std::min(out + boost, 100.0f);
        terms_.ff += boost;
    }
    if (drawing) {
        // Der Sensor sieht das kalte Wasser spaet: nie weiter als 1 K ueber den Sollwert heizen.
        const float ahead = temp + std::max(slope, 0.0f) * settings_.plant.delay;
        out *= std::clamp(set + 1 - ahead, 0.0f, 1.0f);
    }
    return out;
}

void Thermal::enterSteam() {
    clearReady();
    leaveBrew();
    steamHeat_.begin(estimator_.temp(), settings_.steamTempC);
    steamHeat_.disturb();
    steamDrawn_ = false;
    steamPid_.reset(settings_.steamTempC, learnedIntegral_);
}

float Thermal::steam(float dtS) {
    const float set = settings_.steamTempC;
    const float temp = estimator_.temp();
    const float hold = std::clamp(holdAt(settings_.plant, set) + learnedIntegral_, 0.0f, 100.0f);
    terms_ = {};
    // Faellt die Temperatur, wird Dampf entnommen. Das kostet mehr Leistung, als die Heizung hat, und der Sensor
    // zeigt es spaet: sofort voll heizen, bis der Sollwert absehbar wieder erreicht ist.
    if (estimator_.slope() < kSteamDrawSlope && temp < set - kSteamDrawMarginK) {
        steamDrawn_ = true;
    }
    if (steamDrawn_) {
        if (temp + std::max(estimator_.slope(), 0.0f) * settings_.coastS < set - kSteamDrawMarginK) {
            terms_.ff = 100;
            return 100;
        }
        steamDrawn_ = false;
        steamHeat_.coast(temp, set);
    }
    if (steamHeat_.phase() == HeatUp::Phase::Done && steamHeat_.needed(temp, set)) {
        steamHeat_.begin(temp, set);
        steamHeat_.disturb();
    }
    if (steamHeat_.phase() != HeatUp::Phase::Done) {
        const float out =
            steamHeat_.step(heatInput(set, hold, dtS));
        if (steamHeat_.phase() == HeatUp::Phase::Done) {
            steamPid_.reset(set, learnedIntegral_);
        }
        terms_.ff = out;
        return out;
    }
    const float out = steamPid_.step(set, temp, estimator_.slope(), holdAt(settings_.plant, set), dtS, true);
    terms_ = steamPid_.terms();
    return out;
}

bool Thermal::cooledDown() const {
    const float ahead = estimator_.temp() + std::min(estimator_.slope(), 0.0f) * settings_.plant.delay;
    return ahead <= boilerSetRawC() + 1;
}

void Thermal::clearReady() {
    ready_ = false;
    readyS_ = 0;
    unreadyS_ = 0;
}

void Thermal::updateBrewReady(float dtS) {
    const float error = std::fabs(estimator_.temp() - boilerSetRawC());
    const float band = settings_.readyBandK;
    if (ready_) {
        const bool outside = error > band + kReadyLeaveK || groupMissingK() > kGroupLeaveK;
        unreadyS_ = outside ? unreadyS_ + dtS : 0;
        if (unreadyS_ > kReadyLeaveS || error > band + kReadyLostK) {
            clearReady();
        }
        return;
    }
    const bool inside =
        !heatingUp() && error <= band && std::fabs(slope()) <= kReadySlope && groupMissingK() <= kGroupReadyK;
    readyS_ = inside ? readyS_ + dtS : 0;
    ready_ = readyS_ >= kReadyDwellS;
}

void Thermal::updateSteamReady() {
    const float error = std::fabs(estimator_.temp() - settings_.steamTempC);
    ready_ = error <= (ready_ ? kSteamLeaveK : kSteamBandK);
}

int Thermal::etaS() const {
    if (ready_) {
        return 0;
    }
    const float settleS = settings_.coastS + kReadyDwellS;   // so lange braucht der Sensor, um es zu zeigen
    const float warmS = warmupTimeS({boilerNowC(), group_.temp()}, warmup_.stage(), brewSetC(), settings_.plant);
    return static_cast<int>(warmS + settleS - readyS_);
}

} // namespace silvia
