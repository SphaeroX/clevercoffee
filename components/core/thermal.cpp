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
constexpr float kGroupReadyK = 5;
constexpr float kGroupLeaveK = 8;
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
    return holdPower(plant, rawC, brewC() - group_.temp(), settings_.groupTauMin);
}

float Thermal::holdPct() const {
    return holdAt(settings_.plant, boilerSetRawC());
}

void Thermal::settingsChanged(const Settings& before) {
    if (group_.started()) {
        const float shift = holdAt(before.plant, boilerSetRawC()) - holdPct();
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
                    groupAfterPause(last_, brewC(), settings_.plant, settings_.groupTauMin));
        startedWarm_ = true;
    }
    startedWarm_ = startedWarm_ && brewC() >= brewSetC() - kWarmStartK;
    group_.update(brewC(), settings_.groupTauMin, waterFlowing, dtS);
}

float Thermal::brewSetC() const {
    return beanTemp(settings_.beans[settings_.activeBean]);
}

float Thermal::boilerSetC() const {
    // Zuschlag laeuft aus, bevor die Gruppe als warm gilt.
    const float share = std::clamp((groupGapC() - kGroupReadyK) / 10, 0.0f, 1.0f);
    return brewSetC() + settings_.warmupBoostC * share;
}

void Thermal::enterBrew(bool fromStandby) {
    clearReady();
    recoverS_ = 0;
    brewHeat_.begin(estimator_.temp(), boilerSetRawC());
    if (!fromStandby) {
        brewHeat_.disturb();
    }
    brewPid_.reset(boilerSetRawC(), learnedIntegral_);
}

float Thermal::brew(bool drawing, bool pumping, float dtS) {
    const float set = boilerSetRawC();
    const float temp = estimator_.temp();
    const float slope = estimator_.slope();
    const float hold = holdPct();
    terms_ = {};

    if (drawing || slope < -0.05f) {
        brewHeat_.disturb();
    }
    if (!heatingUp() && brewHeat_.needed(temp, set)) {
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
    float out = brewHeat_.step({temp, slope, set, coast, settings_.plant.gain, settings_.coastS, settings_.plant.delay, dtS});
    if (byHeatUp) {
        terms_.ff = out;
        if (!heatingUp()) {
            brewPid_.reset(set, learnedIntegral_);
        }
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
            steamHeat_.step({temp, estimator_.slope(), set, hold, settings_.plant.gain, settings_.coastS, settings_.plant.delay, dtS});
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
        const bool outside = error > band + kReadyLeaveK || groupGapC() > kGroupLeaveK;
        unreadyS_ = outside ? unreadyS_ + dtS : 0;
        if (unreadyS_ > kReadyLeaveS || error > band + kReadyLostK) {
            clearReady();
        }
        return;
    }
    const bool inside =
        !heatingUp() && error <= band && std::fabs(slope()) <= kReadySlope && groupGapC() <= kGroupReadyK;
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
    const float set = boilerSetRawC();
    const float temp = estimator_.temp();
    const PlantModel& plant = settings_.plant;
    float heatS = 0;
    float gap = groupGapC();
    if (set - temp > 1) {
        const float rise = std::max(100 * plant.gain - plant.loss * (0.5f * (set + temp) - plant.ambient), 0.05f);
        heatS = (set - temp) / rise + settings_.coastS;
        const float tau = settings_.groupTauMin * 60;
        gap -= (0.5f * (set + temp) - settings_.sensorOffsetC - group_.temp()) * (1 - std::exp(-heatS / tau));
    }
    const float settleS = heatS + 15 + kReadyDwellS - readyS_;
    // Die Gruppe strebt gegen den Boiler, nicht gegen den Bruehsollwert.
    const float above = boilerSetC() - brewSetC();
    const float soakS = settings_.groupTauMin * 60 * std::log(std::max((gap + above) / (kGroupReadyK + above), 1.0f));
    return static_cast<int>(std::max(settleS, heatS + soakS + kReadyDwellS));
}

} // namespace silvia
