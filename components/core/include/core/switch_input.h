// Flanken eines entprellten Schalters. Zaehlt erst, nachdem seine Stellung beim Start feststeht.
#pragma once

#include <cstdint>

namespace silvia {

enum class Edge : uint8_t { None, Pressed, Released };

class SwitchInput {
  public:
    /// startsOn: Auch "ein" gilt als Anfangsstellung. Sonst muss der Schalter erst sicher aus gewesen sein.
    explicit SwitchInput(bool startsOn = false) : startsOn_(startsOn) {}
    Edge update(bool on);
    /// Anfangsstellung steht fest.
    bool known() const { return known_; }
    bool on() const { return on_; }

  private:
    bool startsOn_;
    uint8_t stableSteps_ = 0;
    bool known_ = false;
    bool last_ = false;
    bool on_ = false;
};

} // namespace silvia
