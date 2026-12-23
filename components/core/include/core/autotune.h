// Autotune: asymmetrischer Relaisversuch um den Bruehsollwert.
// Aus den Geraden der Heiz- und Abkuehlphasen folgen Streckenverstaerkung, Verluste und
// effektive Totzeit (Schnittpunkt der Geraden), daraus die Reglerwerte nach SIMC.
#pragma once

#include "core/types.h"

namespace silvia {

/// Werte von Status::tuneError.
enum class TuneError : uint8_t {
    None = 0,
    Timeout = 1,      // Versuch dauerte zu lange
    Disturbance = 2,  // Wasserentnahme oder unerklaerlicher Temperatursprung
    Inconsistent = 3, // Zyklen widersprechen sich
    OutOfRange = 4,   // Ergebnis unplausibel
    Aborted = 5,      // Bezug, Dampf, Fehler, Ausschalten oder Benutzer
};

class Autotune {
  public:
    static constexpr int kCycles = 4; // der erste wird verworfen

    void start(float setC, float tempC, const PlantModel& plant, float holdPct);
    /// Stellgroesse 0..100 %.
    float step(float tempC, float slope, float dtS);
    void abort();

    bool running() const { return running_; }
    int cycle() const { return cycle_; }
    TuneError error() const { return error_; }
    /// Nur gueltig, wenn !running() und error() == None.
    const PidGains& gains() const { return gains_; }
    const PlantModel& plant() const { return plant_; }

  private:
    struct Line {
        float n = 0, t = 0, y = 0, tt = 0, ty = 0;
        void add(float time, float value);
        float slope() const;
        float at(float time) const;
    };
    struct Cycle {
        float gain = 0, loss = 0, delay = 0;
    };

    void fail(TuneError error);
    void beginPhase(bool heating);
    void endPhase(float tempC);
    void finish();

    bool running_ = false;
    TuneError error_ = TuneError::None;
    float setC_ = 0;
    float highPct_ = 0;
    bool heating_ = false;
    bool lead_ = false;      // Vorlauf bis zum ersten vollstaendigen Zyklus
    float phaseS_ = 0;
    float totalS_ = 0;
    int cycle_ = 0;
    Line line_;
    Line heatLine_;
    float heatS_ = 0;
    Cycle results_[kCycles];
    PidGains gains_;
    PlantModel plant_;
};

/// SIMC fuer eine integrierende Strecke mit Totzeit.
PidGains simcGains(float gain, float delay);

} // namespace silvia
