#include "core/estimator.h"

#include <algorithm>

namespace silvia {

void TempEstimator::update(float measuredC, float dtS) {
    if (!started_) {
        started_ = true;
        temp_ = measuredC;
        slope_ = 0;
        return;
    }
    // Kritisch gedaempft: auf einer Rampe entsteht kein Nachlauf.
    constexpr float kOmega = 0.5f;
    const float error = measuredC - (temp_ + slope_ * dtS);
    temp_ += slope_ * dtS + std::min(2 * kOmega * dtS, 0.8f) * error;
    slope_ += std::min(kOmega * kOmega * dtS, 0.2f) * error;
}

} // namespace silvia
