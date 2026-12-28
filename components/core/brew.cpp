#include "core/brew.h"

namespace silvia {

namespace {
constexpr uint32_t kBackflushWaitMs = 5 * 60000;

uint32_t toMs(float seconds) {
    return static_cast<uint32_t>(seconds * 1000 + 0.5f);
}
} // namespace

void BrewSequencer::start(const Bean& bean, uint32_t nowMs) {
    startMs_ = nowMs;
    preinfuseMs_ = toMs(bean.preinfuseS);
    extractionFromMs_ = preinfuseMs_ > 0 ? preinfuseMs_ + toMs(bean.pauseS) : 0;
    targetMs_ = toMs(bean.targetS);
}

BrewPhase BrewSequencer::phase(uint32_t nowMs) const {
    const uint32_t t = elapsedMs(nowMs);
    if (t >= extractionFromMs_) {
        return BrewPhase::Extraction;
    }
    return t < preinfuseMs_ ? BrewPhase::Preinfusion : BrewPhase::Pause;
}

bool BrewSequencer::timeReached(uint32_t nowMs) const {
    return targetMs_ > 0 && elapsedMs(nowMs) >= extractionFromMs_ + targetMs_;
}

void BackflushSequencer::arm(uint8_t cycles, float fillS, float flushS, uint32_t nowMs) {
    *this = BackflushSequencer{};
    cycles_ = cycles;
    fillMs_ = toMs(fillS);
    flushMs_ = toMs(flushS);
    phaseStartMs_ = nowMs;
}

void BackflushSequencer::start(uint32_t nowMs) {
    cycle_ = 1;
    filling_ = true;
    phaseStartMs_ = nowMs;
}

bool BackflushSequencer::step(uint32_t nowMs) {
    const uint32_t t = nowMs - phaseStartMs_;
    if (waiting()) {
        return t < kBackflushWaitMs;
    }
    if (filling_) {
        if (t >= fillMs_) {
            filling_ = false;
            phaseStartMs_ = nowMs;
        }
        return true;
    }
    if (t < flushMs_) {
        return true;
    }
    if (cycle_ >= cycles_) {
        return false;
    }
    ++cycle_;
    filling_ = true;
    phaseStartMs_ = nowMs;
    return true;
}

} // namespace silvia
