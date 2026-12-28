// Autotune: kurze Heizimpulse um den Bruehsollwert, dazwischen Abkuehlen.
// Vor und nach jedem Impuls liegt eine Abkuehlgerade. Ihr Abstand ergibt die Streckenverstaerkung, ihre
// Steigung die Verluste, der zeitliche Schwerpunkt des Anstiegs die Verzoegerung; daraus die Reglerwerte
// in Anlehnung an SIMC. Gemessen wird nur bei beruhigtem Sensor, darum stoert ein traeger Sensor nicht.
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
    static constexpr int kCycles = 3; // der erste liefert nur Startwerte

    void start(float setC, float tempC, const PlantModel& plant);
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
        void add(const Line& other);
        float slope() const;
        float at(float time) const;
    };
    struct Cycle {
        float gain = 0, loss = 0, delay = 0;
    };

    void fail(TuneError error);
    void beginPulse(float y);
    void endCycle(float tempC);
    void finish();

    bool running_ = false;
    TuneError error_ = TuneError::None;
    float setC_ = 0;
    float highPct_ = 0;
    bool heating_ = false;
    bool lead_ = false;      // Vorlauf: erst unter den Sollwert abkuehlen
    float phaseS_ = 0;       // seit Beginn der Phase
    float pulseS_ = 0;       // seit Beginn des Heizimpulses
    float totalS_ = 0;
    int cycle_ = 0;
    float startY_ = 0;       // Abweichung zu Beginn des Impulses
    float settleS_ = 0;      // ab hier ist der Sensor beruhigt, 0: Hoechstwert noch nicht erreicht
    float areaKs_ = 0;       // Integral der Abweichung vom Impuls bis zum beruhigten Sensor
    float areaS_ = 0;
    // Die Gruppe zieht nach dem Impuls Waerme ab, die Abkuehlkurve ist leicht krumm. Darum gelten nur
    // die Stuecke direkt nach und direkt vor einem Impuls. Zeiten ab Beginn des jeweiligen Impulses.
    Line line_;              // Anfang des Abkuehlens
    Line recent_, older_;    // die letzten Sekunden davor
    Line before_;            // recent_ + older_ des vorigen Durchgangs
    float beforeShiftS_ = 0;
    Cycle results_[kCycles];
    PidGains gains_;
    PlantModel plant_;
};

/// Angelehnt an SIMC fuer eine integrierende Strecke, deren Verzoegerung ueberwiegend vom Sensor kommt.
PidGains simcGains(float gain, float delay);

} // namespace silvia
