#include "core/switch_input.h"

namespace silvia {

Edge SwitchInput::update(bool on) {
    constexpr uint8_t kStableSteps = 5;
    if (!known_) {
        const bool counts = !on || startsOn_;
        stableSteps_ = !counts ? 0 : on == last_ ? stableSteps_ + 1 : 1;
        last_ = on;
        known_ = stableSteps_ >= kStableSteps;
        on_ = known_ && on;
        return Edge::None;
    }
    if (on == on_) {
        return Edge::None;
    }
    on_ = on;
    return on ? Edge::Pressed : Edge::Released;
}

} // namespace silvia
