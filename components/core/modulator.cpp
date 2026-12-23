#include "core/modulator.h"

#include <algorithm>

namespace silvia {

namespace {
constexpr float kSolidPct = 99.5f;
constexpr uint32_t kQuantumMs = 20;    // ganze Netzperioden, sonst Gleichanteil
constexpr uint32_t kMinPulseMs = 60;
constexpr uint32_t kFlashGapMs = 240;
constexpr uint32_t kReadyWindowMs = 4000;
constexpr float kReadyMaxPct = 30;     // darueber waeren es lange Bloecke statt kurzer Blitze

constexpr uint32_t kSignalOnMs = 100;
constexpr uint32_t kSignalPeriodMs = 260;
constexpr uint32_t kSignalMs = 5 * kSignalPeriodMs;
} // namespace

void Modulator::set(float pct, LampPattern pattern, LampMode mode) {
    pct_ = pct > 0 ? std::min(pct, 100.0f) : 0; // NaN => 0
    if (pattern == LampPattern::Ready && pattern_ != LampPattern::Ready) {
        signalPending_ = mode != LampMode::Off;
    }
    if (pattern != LampPattern::Ready || mode == LampMode::Off) {
        signalPending_ = false;
        signalMs_ = 0;
    }
    pattern_ = pattern;
    mode_ = mode;
    sinceSetMs_ = 0;
}

void Modulator::off() {
    pct_ = 0;
    pattern_ = LampPattern::Plain;
    creditMs_ = 0;
    windowLenMs_ = 0;
    signalMs_ = 0;
    signalPending_ = false;
}

bool Modulator::deadman() const {
    return sinceSetMs_ >= kDeadmanMs;
}

uint32_t Modulator::windowMs() const {
    if (pattern_ == LampPattern::Ready && mode_ == LampMode::Continuous && pct_ <= kReadyMaxPct) {
        return kReadyWindowMs;
    }
    return pct_ >= 50 ? 1000 : 2000;
}

void Modulator::planPulse() {
    phaseMs_ = 0;
    windowLenMs_ = windowMs();
    flashes_ = windowLenMs_ == kReadyWindowMs ? 2 : 1;
    const float each = std::max(creditMs_, 0.0f) / static_cast<float>(flashes_);
    const uint32_t longest = windowLenMs_ / flashes_ - (flashes_ > 1 ? kFlashGapMs : 0);
    pulseMs_ = std::min(static_cast<uint32_t>(each) / kQuantumMs * kQuantumMs, longest);
    if (pulseMs_ < kMinPulseMs) {
        pulseMs_ = 0; // Guthaben wandert ins naechste Fenster
    }
}

bool Modulator::finish(bool on) {
    if (on) {
        creditMs_ -= kTickMs;
    }
    return on;
}

bool Modulator::tick() {
    if (deadman()) {
        off();
        return false;
    }
    sinceSetMs_ += kTickMs;

    if (pct_ <= 0) {
        creditMs_ = std::min(creditMs_, 0.0f);
        windowLenMs_ = 0;
        signalMs_ = 0;
        return false;
    }
    if (pct_ >= kSolidPct) {
        creditMs_ = 0;
        windowLenMs_ = 0;
        signalMs_ = 0;
        return true;
    }

    creditMs_ = std::min(creditMs_ + pct_ / 100 * kTickMs, static_cast<float>(kReadyWindowMs));

    if (signalPending_) {
        signalPending_ = false;
        signalMs_ = kSignalMs;
        windowLenMs_ = 0;
    }
    if (signalMs_ > 0) {
        const uint32_t t = (kSignalMs - signalMs_) % kSignalPeriodMs;
        signalMs_ -= kTickMs;
        return finish(t < kSignalOnMs);
    }

    if (windowLenMs_ == 0 || phaseMs_ >= windowLenMs_) {
        planPulse();
    }
    const uint32_t slot = pulseMs_ + kFlashGapMs;
    const bool on = phaseMs_ < slot * flashes_ && phaseMs_ % slot < pulseMs_;
    phaseMs_ += kTickMs;
    return finish(on);
}

} // namespace silvia
