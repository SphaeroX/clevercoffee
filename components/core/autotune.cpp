#include "core/autotune.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kBandK = 0.8f;       // so weit unter dem Sollwert beginnt der naechste Impuls
constexpr float kPulseS = 45;
constexpr float kPulseK = 4;      // gewuenschter Temperaturanstieg je Impuls
// Beruhigt ist der Sensor nach einem Vielfachen der Zeit vom Impulsende bis zum Hoechstwert.
constexpr float kSettleFactor = 1.8f;
constexpr float kSettleMinS = 25;
constexpr float kSettleMaxS = 130;
constexpr float kFitS = 60;          // Laenge der Geradenstuecke
constexpr float kMaxPhaseS = 600;
constexpr float kMaxTotalS = 2400;
constexpr float kMinRiseK = 1;

struct Spread {
    float mean, relative;
};

Spread spread(float a, float b) {
    const float mean = (a + b) / 2;
    return {mean, mean > 0 ? std::fabs(a - b) / mean : 1e9f};
}

float pulsePower(float gain) {
    return std::clamp(kPulseK / (gain * kPulseS), 12.0f, 80.0f);
}

bool inside(float v, float lo, float hi) {
    return v >= lo && v <= hi; // NaN => false
}
} // namespace

PidGains simcGains(float gain, float delay) {
    // Der groesste Teil der gemessenen Verzoegerung ist Traegheit des Sensors, keine Totzeit; die gleicht der
    // D-Anteil aus. Dazu kommt ein fester Zuschlag, vor allem fuer den Messfilter: Er zaehlt nur bei schnellen Sensoren.
    // An der Silvia E (0,00419 und 38,7 s) ergibt das die erprobten Werte 6 / 280 / 20.
    constexpr float kLagShare = 0.65f;
    constexpr float kExtraS = 15;
    const float pace = kLagShare * delay + kExtraS;
    return {1 / (gain * pace), 7 * pace, delay / 2};
}

void Autotune::Line::add(float time, float value) {
    n += 1;
    t += time;
    y += value;
    tt += time * time;
    ty += time * value;
}

void Autotune::Line::add(const Line& other) {
    n += other.n;
    t += other.t;
    y += other.y;
    tt += other.tt;
    ty += other.ty;
}

float Autotune::Line::slope() const {
    const float den = n * tt - t * t;
    return den > 0 ? (n * ty - t * y) / den : 0;
}

float Autotune::Line::at(float time) const {
    return n > 0 ? y / n + slope() * (time - t / n) : 0;
}

void Autotune::start(float setC, float tempC, const PlantModel& plant) {
    *this = Autotune{};
    running_ = true;
    setC_ = setC;
    plant_ = plant;
    highPct_ = pulsePower(plant.gain);
    cycle_ = 1;
    lead_ = tempC > setC;
    if (!lead_) {
        beginPulse(tempC - setC);
    }
}

void Autotune::beginPulse(float y) {
    before_ = recent_;
    before_.add(older_);
    recent_ = {};
    older_ = {};
    beforeShiftS_ = pulseS_;
    line_ = {};
    heating_ = true;
    lead_ = false;
    phaseS_ = 0;
    pulseS_ = 0;
    settleS_ = 0;
    areaKs_ = 0;
    areaS_ = 0;
    startY_ = y;
}

void Autotune::fail(TuneError error) {
    running_ = false;
    error_ = error;
}

void Autotune::abort() {
    if (running_) {
        fail(TuneError::Aborted);
    }
}

float Autotune::step(float tempC, float slope, float dtS) {
    if (!running_) {
        return 0;
    }
    phaseS_ += dtS;
    pulseS_ += dtS;
    totalS_ += dtS;
    const float y = tempC - setC_;
    if (slope < -0.25f || std::fabs(y) > 8) {
        fail(TuneError::Disturbance);
        return 0;
    }
    if (phaseS_ > kMaxPhaseS || totalS_ > kMaxTotalS) {
        fail(TuneError::Timeout);
        return 0;
    }
    if (lead_) {
        if (y <= -kBandK) {
            beginPulse(y);
        }
        return heating_ ? highPct_ : 0;
    }
    if (heating_ && phaseS_ >= kPulseS) {
        heating_ = false;
        phaseS_ = 0;
    }
    if (!heating_ && settleS_ == 0 && slope < 0) {
        settleS_ = std::clamp(kSettleFactor * phaseS_, kSettleMinS, kSettleMaxS);
    }
    if (heating_ || settleS_ == 0 || phaseS_ < settleS_) {
        areaKs_ += y * dtS;
        areaS_ += dtS;
    } else {
        if (phaseS_ < settleS_ + kFitS) {
            line_.add(pulseS_, y);
        }
        if (recent_.n * dtS >= kFitS / 2) {
            older_ = recent_;
            recent_ = {};
        }
        recent_.add(pulseS_, y);
        if (y <= -kBandK && phaseS_ >= settleS_ + kFitS) {
            endCycle(tempC);
            if (running_) {
                beginPulse(y);
            }
        }
    }
    return running_ && heating_ ? highPct_ : 0;
}

void Autotune::endCycle(float tempC) {
    const float down = line_.slope();
    Cycle& c = results_[cycle_ - 1];
    if (cycle_ == 1) {
        // Noch keine Gerade davor: gleiche Steigung annehmen, das genuegt fuer die Leistung der naechsten Impulse.
        const float rise = line_.at(0) - startY_;
        if (rise < kMinRiseK) {
            fail(TuneError::OutOfRange);
            return;
        }
        highPct_ = pulsePower(rise / (highPct_ * kPulseS));
        ++cycle_;
        return;
    }

    // Die Geraden sind leicht verschieden steil. Verglichen wird im Schwerpunkt des Anstiegs, der selbst vom
    // Abstand abhaengt; wenige Schritte genuegen.
    float middle = kPulseS;
    float rise = 0;
    for (int i = 0; i < 5; ++i) {
        rise = line_.at(middle) - before_.at(middle + beforeShiftS_);
        if (!(rise >= kMinRiseK)) {
            fail(TuneError::OutOfRange);
            return;
        }
        // Flaeche zwischen Messung und den Geraden (davor bis zum Schwerpunkt, danach die neue) ist im Schwerpunkt null.
        const float lineArea = middle * before_.at(beforeShiftS_ + middle / 2) +
                               (areaS_ - middle) * line_.at((areaS_ + middle) / 2);
        middle = std::clamp(middle + (lineArea - areaKs_) / rise, 0.0f, areaS_);
    }
    c.gain = rise / (highPct_ * kPulseS);
    c.loss = -down / (tempC + kBandK - plant_.ambient);
    c.delay = middle - kPulseS / 2;
    if (cycle_ == kCycles) {
        finish();
        return;
    }
    ++cycle_;
}

void Autotune::finish() {
    const Cycle* r = results_ + 1;
    const Spread gain = spread(r[0].gain, r[1].gain);
    const Spread delay = spread(r[0].delay, r[1].delay);
    const Spread loss = spread(r[0].loss, r[1].loss);
    if (!inside(gain.mean, 0.0015f, 0.015f) || !inside(delay.mean, 2, kMaxDelayS) || !inside(loss.mean, 0.0001f, 0.005f)) {
        fail(TuneError::OutOfRange);
        return;
    }
    if (gain.relative > 0.25f || delay.relative > 0.4f || loss.relative > 0.5f) {
        fail(TuneError::Inconsistent);
        return;
    }
    plant_.valid = true;
    plant_.gain = gain.mean;
    plant_.delay = delay.mean;
    plant_.loss = loss.mean;
    gains_ = simcGains(gain.mean, delay.mean);
    running_ = false;
}

} // namespace silvia
