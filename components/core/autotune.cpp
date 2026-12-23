#include "core/autotune.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kBandK = 0.8f;
constexpr float kLimitK = 4;
constexpr float kFitFromS = 28;     // vorher ist der Sensor noch nicht eingeschwungen
constexpr float kMinPhaseS = 45;
constexpr float kMaxPhaseS = 400;
constexpr float kMaxTotalS = 2400;
constexpr float kHeatSlope = 0.09f; // K/s, gewuenschte Steigung in der Heizphase

struct Spread {
    float mean, relative;
};

Spread spread(float a, float b, float c) {
    const float mean = (a + b + c) / 3;
    const float range = std::max({a, b, c}) - std::min({a, b, c});
    return {mean, mean > 0 ? range / mean : 1e9f};
}

bool inside(float v, float lo, float hi) {
    return v >= lo && v <= hi; // NaN => false
}
} // namespace

PidGains simcGains(float gain, float delay) {
    // Etwas ruhiger als die Standardwahl (= delay): Reserve fuer Pulsfenster und Modellfehler.
    const float closedLoop = 1.4f * delay;
    return {1 / (gain * (closedLoop + delay)), 4 * (closedLoop + delay), delay / 3};
}

void Autotune::Line::add(float time, float value) {
    n += 1;
    t += time;
    y += value;
    tt += time * time;
    ty += time * value;
}

float Autotune::Line::slope() const {
    const float den = n * tt - t * t;
    return den > 0 ? (n * ty - t * y) / den : 0;
}

float Autotune::Line::at(float time) const {
    return n > 0 ? y / n + slope() * (time - t / n) : 0;
}

void Autotune::start(float setC, float tempC, const PlantModel& plant, float holdPct) {
    *this = Autotune{};
    running_ = true;
    setC_ = setC;
    plant_ = plant;
    highPct_ = std::clamp(holdPct + kHeatSlope / plant.gain, 15.0f, 80.0f);
    lead_ = tempC > setC;
    cycle_ = 1;
    beginPhase(!lead_);
}

void Autotune::beginPhase(bool heating) {
    heating_ = heating;
    phaseS_ = 0;
    line_ = {};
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
    if (phaseS_ >= kFitFromS) {
        line_.add(phaseS_, y);
    }

    const float travel = heating_ ? y : -y;
    const bool longEnough = phaseS_ >= kMinPhaseS || (lead_ && phaseS_ > 1);
    if ((travel >= kBandK && longEnough) || (travel >= kLimitK && phaseS_ > kFitFromS + 5)) {
        endPhase(tempC);
    } else if (heating_ && phaseS_ > 90 && slope < 0.03f && highPct_ < 80) {
        // Verluste unterschaetzt (kalte Gruppe): kraeftiger heizen und die Phase neu messen.
        highPct_ = std::min(highPct_ + 15, 80.0f);
        beginPhase(true);
    }
    return running_ && heating_ ? highPct_ : 0;
}

void Autotune::endPhase(float tempC) {
    if (lead_) {
        lead_ = false;
        beginPhase(true);
        return;
    }
    if (heating_) {
        heatLine_ = line_;
        heatS_ = phaseS_;
        beginPhase(false);
        return;
    }

    const float up = heatLine_.slope();
    const float down = line_.slope();
    Cycle& c = results_[cycle_ - 1];
    c.gain = (up - down) / highPct_;
    c.loss = -down / (tempC + kBandK - plant_.ambient);
    // Verlaengerte Heizgerade und Abkuehlgerade schneiden sich eine effektive Totzeit nach dem Abschalten.
    c.delay = up > down ? (line_.at(0) - heatLine_.at(heatS_)) / (up - down) : 0;

    if (cycle_ == kCycles) {
        finish();
        return;
    }
    if (cycle_ == 1 && c.gain > 0) {
        highPct_ = std::clamp((kHeatSlope - down) / c.gain, 15.0f, 80.0f);
    }
    ++cycle_;
    beginPhase(true);
}

void Autotune::finish() {
    const Cycle* r = results_ + 1;
    const Spread gain = spread(r[0].gain, r[1].gain, r[2].gain);
    const Spread delay = spread(r[0].delay, r[1].delay, r[2].delay);
    const Spread loss = spread(r[0].loss, r[1].loss, r[2].loss);
    if (!inside(gain.mean, 0.0015f, 0.015f) || !inside(delay.mean, 2, 30) || !inside(loss.mean, 0.0001f, 0.005f)) {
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
