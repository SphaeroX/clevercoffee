// Entprellt einen Schalter und haelt kurze Tastendruecke fest, bis die Regeltask sie gelesen hat.
#pragma once

#include <cstdint>

namespace silvia {

class Debouncer {
  public:
    static constexpr uint32_t kStableMs = 30;

    void sample(bool pressed, uint32_t nowMs) {
        if (!started_ || pressed != raw_) {
            started_ = true;
            raw_ = pressed;
            sinceMs_ = nowMs;
            return;
        }
        if (nowMs - sinceMs_ < kStableMs) return;
        stable_ = raw_;
        known_ = true;
        if (stable_) latched_ = true;
    }

    bool known() const { return known_; }

    /// Vor der ersten stabilen Messung gilt der Schalter als betaetigt: So kann er nichts ausloesen,
    /// denn die Ablaufsteuerung verlangt nach dem Start zuerst eine Aus-Stellung.
    bool take() {
        if (!known_) return true;
        const bool result = stable_ || latched_;
        latched_ = false;
        return result;
    }

  private:
    bool started_ = false;
    bool known_ = false;
    bool raw_ = false;
    bool stable_ = false;
    bool latched_ = false;
    uint32_t sinceMs_ = 0;
};

} // namespace silvia
