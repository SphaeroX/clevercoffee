#include "core/pid.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kSetpointWeight = 0.5f;
constexpr float kIntegralMin = -60;
constexpr float kIntegralMax = 100;
} // namespace

void Pid::setGains(const PidGains& gains) {
    const float before = gains_.kp * (error_ - gains_.td * slope_);
    const float after = gains.kp * (error_ - gains.td * slope_);
    terms_.i = std::clamp(terms_.i + before - after, kIntegralMin, kIntegralMax);
    gains_ = gains;
}

void Pid::reset(float setC, float integral) {
    terms_ = {};
    terms_.i = std::clamp(integral, kIntegralMin, kIntegralMax);
    setFiltered_ = setC;
    error_ = 0;
    slope_ = 0;
}

float Pid::step(float setC, float tempC, float slope, float ffPct, float dtS, bool integrate) {
    // Gewichteter Sollwert, gleichwertig zur 2-DOF-Form, aber ohne Versatz im I-Anteil.
    const float filterS = gains_.ti > 0 ? gains_.ti : 60.0f;
    setFiltered_ += (setC - setFiltered_) * dtS / (filterS + dtS);
    error_ = kSetpointWeight * setC + (1 - kSetpointWeight) * setFiltered_ - tempC;
    slope_ = slope;

    terms_.p = gains_.kp * error_;
    terms_.d = -gains_.kp * gains_.td * slope;
    terms_.ff = ffPct;

    const float raw = terms_.sum();
    const float out = std::clamp(raw, 0.0f, 100.0f);
    if (integrate) {
        const float trackS = std::max(std::sqrt(gains_.ti * gains_.td), 8.0f);
        const float rate = gains_.ti > 0 ? gains_.kp / gains_.ti * error_ : 0.0f;
        terms_.i += dtS * (rate + (out - raw) / trackS);
        terms_.i = std::clamp(terms_.i, kIntegralMin, kIntegralMax);
    }
    return out;
}

} // namespace silvia
