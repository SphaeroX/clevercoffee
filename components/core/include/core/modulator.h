// Setzt Heizleistung in SSR-Pulse um und zeichnet dabei das Lampenmuster.
// Energieneutral: Blinkpulse werden aus dem Leistungskonto des Reglers bezahlt.
#pragma once

#include "core/types.h"

namespace silvia {

constexpr uint32_t kTickMs = 10;
constexpr uint32_t kDeadmanMs = 1000;

class Modulator {
  public:
    /// Neuer Sollwert vom Regler; muss mindestens alle kDeadmanMs kommen.
    void set(float pct, LampPattern pattern, LampMode mode);
    /// Sofort aus, Leistungskonto geloescht.
    void off();
    /// Alle kTickMs aufrufen. Rueckgabe: SSR an?
    bool tick();
    /// true, wenn der Regler zu lange nichts geliefert hat.
    bool deadman() const;

  private:
    uint32_t windowMs() const;
    void planPulse();
    bool finish(bool on);

    float pct_ = 0;
    LampPattern pattern_ = LampPattern::Plain;
    LampMode mode_ = LampMode::Continuous;
    float creditMs_ = 0;      // geschuldete Einschaltzeit; nur das Signal darf ins Minus
    uint32_t sinceSetMs_ = kDeadmanMs;
    uint32_t phaseMs_ = 0;    // Zeit im laufenden Fenster
    uint32_t windowLenMs_ = 0;
    uint32_t pulseMs_ = 0;    // Laenge eines Pulses in diesem Fenster
    uint8_t flashes_ = 1;     // Pulse in diesem Fenster
    uint32_t signalMs_ = 0;   // Restzeit des einmaligen Bereit-Signals
    bool signalPending_ = false;
};

} // namespace silvia
