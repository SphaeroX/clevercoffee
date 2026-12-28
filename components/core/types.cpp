#include "core/types.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace silvia {

namespace {

bool fix(float& value, float lo, float hi, float fallback) {
    const float before = value;
    value = std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
    return !(value == before);
}

/// 0 bedeutet "aus" und bleibt erhalten.
bool fixOptional(float& value, float lo, float hi) {
    if (value == 0) {
        return false;
    }
    if (!std::isfinite(value) || value < 0) {
        value = 0;
        return true;
    }
    return fix(value, lo, hi, 0);
}

template <typename E> bool fixEnum(E& value, E last, E fallback) {
    if (static_cast<uint8_t>(value) <= static_cast<uint8_t>(last)) {
        return false;
    }
    value = fallback;
    return true;
}

template <size_t N> bool terminate(char (&text)[N]) {
    if (std::memchr(text, 0, N)) {
        return false;
    }
    text[N - 1] = 0;
    return true;
}

bool sanitize(Bean& b) {
    const Bean def;
    bool changed = terminate(b.name);
    changed |= fixEnum(b.species, Species::Blend, def.species);
    changed |= fixEnum(b.roast, Roast::Dark, def.roast);
    changed |= fixOptional(b.tempC, 80, 105);
    changed |= fixOptional(b.preinfuseS, 0.5f, 30);
    changed |= fixOptional(b.pauseS, 0.5f, 30);
    changed |= fixOptional(b.targetS, 1, 120);
    changed |= fixOptional(b.targetG, 5, 200);
    changed |= fix(b.doseG, 5, 30, def.doseG);
    changed |= fixOptional(b.goalS, 10, 90);
    changed |= fixOptional(b.grind, 0.01f, kMaxGrind);
    return changed;
}

} // namespace

bool sanitize(Settings& s) {
    const Settings def;
    bool changed = false;

    if (s.hw.sensor != SensorType::Tsic306 && s.hw.sensor != SensorType::Ds18b20) {
        // Ein unbekannter Sensortyp heisst: der Verdrahtung ist nicht zu trauen.
        s.hw.sensor = def.hw.sensor;
        s.hw.confirmed = false;
        changed = true;
    }

    for (Bean& bean : s.beans) {
        changed |= sanitize(bean);
    }
    if (s.beanCount < 1 || s.beanCount > kMaxBeans) {
        s.beanCount = s.beanCount < 1 ? 1 : kMaxBeans;
        changed = true;
    }
    if (s.activeBean >= s.beanCount) {
        s.activeBean = 0;
        changed = true;
    }

    changed |= fix(s.pid.kp, 0.5f, 60, def.pid.kp);
    changed |= s.pid.ti != 0 && fix(s.pid.ti, 5, 1000, def.pid.ti);
    changed |= fix(s.pid.td, 0, 60, def.pid.td);

    changed |= fix(s.plant.gain, 0.0015f, 0.015f, def.plant.gain);
    changed |= fix(s.plant.delay, 1, kMaxDelayS, def.plant.delay);
    changed |= fix(s.plant.loss, 0.0001f, 0.005f, def.plant.loss);
    changed |= fix(s.plant.ambient, 5, 40, def.plant.ambient);

    changed |= fix(s.sensorOffsetC, 0, 20, def.sensorOffsetC);
    changed |= fix(s.steamTempC, 110, 135, def.steamTempC);
    changed |= fix(s.brewBoostPct, 0, 100, def.brewBoostPct);
    changed |= fix(s.warmupBoostC, 0, 8, def.warmupBoostC);
    changed |= fix(s.groupTauMin, 1, 30, def.groupTauMin);
    changed |= fix(s.coastS, 2, 40, def.coastS);
    changed |= fix(s.readyBandK, 0.2f, 2, def.readyBandK);

    changed |= fixEnum(s.lamp, LampMode::Continuous, def.lamp);
    changed |= fixEnum(s.powerOn, PowerOn::Restore, def.powerOn);
    changed |= fix(s.standbyMin, 1, 240, def.standbyMin);

    changed |= fix(s.scale.lagS, 0, 4, def.scale.lagS);
    changed |= fix(s.grinder.step, 0.01f, 10, def.grinder.step);
    changed |= fix(s.grinder.slope, -1000, 1000, def.grinder.slope);
    changed |= fix(s.grinder.trust, 0, 1e9f, def.grinder.trust);
    changed |= terminate(s.scale.address);
    changed |= terminate(s.scale.name);

    if (s.backflushCycles < 1 || s.backflushCycles > 20) {
        s.backflushCycles = std::clamp<uint8_t>(s.backflushCycles, 1, 20);
        changed = true;
    }
    changed |= fix(s.backflushFillS, 2, 15, def.backflushFillS);
    changed |= fix(s.backflushFlushS, 3, 30, def.backflushFlushS);
    return changed;
}

float recommendedTemp(Species species, Roast roast) {
    const float arabica = roast == Roast::Light ? 95.0f : roast == Roast::Dark ? 90.0f : 93.0f;
    const float cooler = species == Species::Robusta ? 3.0f : species == Species::Blend ? 1.0f : 0.0f;
    return arabica - cooler;
}

float goalTime(const Bean& bean) {
    if (bean.goalS > 0) {
        return bean.goalS;
    }
    // Gleicher Fluss, mehr in der Tasse: Die Zeit waechst mit dem Verhaeltnis von Getraenk zu Pulver.
    const float atDouble = bean.roast == Roast::Light ? 30.0f : bean.roast == Roast::Dark ? 26.0f : 28.0f;
    const float ratio = bean.targetG > 0 ? bean.targetG / bean.doseG : 2.0f;
    return std::round(std::clamp(atDouble * ratio / 2, 20.0f, 40.0f));
}

float beanTemp(const Bean& bean) {
    return bean.tempC > 0 ? bean.tempC : recommendedTemp(bean.species, bean.roast);
}

} // namespace silvia
