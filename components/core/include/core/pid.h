// PID mit Vorsteuerung. Der I-Anteil ist die Abweichung von der Vorsteuerung und darf negativ sein.
#pragma once

#include "core/types.h"

namespace silvia {

struct PidTerms {
    float p = 0, i = 0, d = 0, ff = 0;
    float sum() const { return p + i + d + ff; }
};

class Pid {
  public:
    explicit Pid(const PidGains& gains) : gains_(gains) {}

    /// Stossfrei: der I-Anteil gleicht den Sprung aus.
    void setGains(const PidGains& gains);
    const PidGains& gains() const { return gains_; }

    /// Regelung neu beginnen, `integral` = vorbelegte Abweichung von der Vorsteuerung.
    void reset(float setC, float integral);
    /// Rueckgabe 0..100 %. `integrate == false` friert den I-Anteil ein.
    float step(float setC, float tempC, float slope, float ffPct, float dtS, bool integrate);
    /// Gleicht einen Modellwechsel aus, damit die Summe aus Vorsteuerung und I gleich bleibt.
    void shiftIntegral(float delta) { terms_.i += delta; }

    const PidTerms& terms() const { return terms_; }

  private:
    PidGains gains_;
    PidTerms terms_;
    float setFiltered_ = 0;
    float error_ = 0;
    float slope_ = 0;
};

} // namespace silvia
