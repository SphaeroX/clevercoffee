// Zeitlicher Ablauf von Bezug und Rueckspuelen. Nur Phasen, keine Entscheidung ueber Zustaende.
#pragma once

#include "core/types.h"

namespace silvia {

constexpr uint32_t kMaxBrewMs = 120000;

class BrewSequencer {
  public:
    void start(const Bean& bean, uint32_t nowMs);
    BrewPhase phase(uint32_t nowMs) const;
    uint32_t elapsedMs(uint32_t nowMs) const { return nowMs - startMs_; }
    /// Dauer der Extraktion, ohne Praeinfusion und Pause.
    uint32_t extractionMs(uint32_t nowMs) const {
        const uint32_t t = elapsedMs(nowMs);
        return t > extractionFromMs_ ? t - extractionFromMs_ : 0;
    }
    /// Zeitziel erreicht? targetS zaehlt nur die Extraktion, ohne Praeinfusion und Pause.
    bool timeReached(uint32_t nowMs) const;

  private:
    uint32_t startMs_ = 0;
    uint32_t preinfuseMs_ = 0;
    uint32_t extractionFromMs_ = 0;
    uint32_t targetMs_ = 0;
};

class BackflushSequencer {
  public:
    /// Bereit, wartet auf eine neue Flanke des Bruehschalters.
    void arm(uint8_t cycles, float fillS, float flushS, uint32_t nowMs);
    void start(uint32_t nowMs);
    /// false, sobald das Programm fertig oder die Wartezeit abgelaufen ist.
    bool step(uint32_t nowMs);

    bool waiting() const { return cycle_ == 0; }
    /// Fuellphase: Pumpe und Ventil an; sonst beide aus.
    bool filling() const { return filling_; }
    int cycle() const { return cycle_; }

  private:
    uint8_t cycles_ = 0;
    uint32_t fillMs_ = 0;
    uint32_t flushMs_ = 0;
    uint32_t phaseStartMs_ = 0;
    int cycle_ = 0;
    bool filling_ = false;
};

} // namespace silvia
