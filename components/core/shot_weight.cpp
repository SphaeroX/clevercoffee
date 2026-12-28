#include "core/shot_weight.h"

#include <algorithm>
#include <cmath>

namespace silvia {

namespace {
constexpr float kBaseStableS = 0.6f;
constexpr float kMaxFlow = 10;       // g/s
constexpr float kAbsorbS = 1;
constexpr float kStillFlow = 0.06f;
constexpr float kMaxStopFlow = 5;    // ein Ruckeln an der Tasse darf den Bezug nicht frueh beenden
} // namespace

void ShotWeight::begin(bool tareRequested) {
    *this = ShotWeight{};
    tare_ = tareRequested;
}

float ShotWeight::gramsAfterStop(float lagS) const {
    return grams_ + stopFlow() * lagS;
}

float ShotWeight::stopFlow() const {
    return std::min(flow_, kMaxStopFlow);
}

void ShotWeight::findBase(float weightG, float dtS) {
    if (stableS_ < 0) {
        if (timeS_ > kBaseWindowS) {
            return; // Waage kam zu spaet: der Ruhewert ist unbekannt
        }
        firstG_ = base_ = weightG;
        stableS_ = 0;
        return;
    }
    if (std::fabs(weightG - base_) > 0.5f) {
        base_ = weightG;
        stableS_ = 0;
    } else {
        base_ += 0.3f * (weightG - base_);
        stableS_ += dtS;
    }
    const bool tarePending = tare_ && std::fabs(firstG_) > 1 && std::fabs(weightG) > 1;
    haveBase_ = (stableS_ >= kBaseStableS && !tarePending) || timeS_ >= kBaseWindowS;
}

void ShotWeight::update(bool valid, float weightG, float dtS) {
    timeS_ += dtS;
    if (!valid || !std::isfinite(weightG)) {
        gapS_ += dtS;
        stillS_ = 0;
        if (haveBase_ && pumping_) {
            grams_ += flow_ * dtS;
            smooth_ = grams_;
        }
        return;
    }
    if (!haveBase_) {
        findBase(weightG, dtS);
        return;
    }

    // Spruenge, die kein Fluss erklaert, sind Tara, Tasse oder Beruehrung: Ruhewert mitziehen.
    const float expected = gapS_ > 0 ? grams_ : smooth_ + flow_ * dtS;
    const float allowed = std::min(3 + kMaxFlow * (dtS + gapS_), 15.0f);
    gapS_ = 0;
    const float jump = weightG - base_ - expected;
    if (std::fabs(jump) > allowed) {
        absorbS_ = kAbsorbS;
        disturbed_ = true;
    }
    if (absorbS_ > 0) {
        absorbS_ -= dtS;
        base_ += jump;
    }
    if (weightG < base_ - 1) {
        base_ = weightG;
    }
    grams_ = weightG - base_;

    const float error = grams_ - (smooth_ + flow_ * dtS);
    constexpr float kOmega = 1.2f;
    smooth_ += flow_ * dtS + std::min(2 * kOmega * dtS, 0.8f) * error;
    flow_ = std::clamp(flow_ + std::min(kOmega * kOmega * dtS, 0.4f) * error, 0.0f, kMaxFlow);
    stillS_ = flow_ < kStillFlow ? stillS_ + dtS : 0;
}

} // namespace silvia
