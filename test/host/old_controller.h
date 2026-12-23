// Nachbau des alten Reglers nur zum Vergleich (Kp 62, Tn 52, Tv 11,5, I-Grenze 55, je 1000-ms-Fenster,
// Heizung in den ersten 10 s des Bezugs aus). Die Bibliothek (Fork von Arduino-PID) liegt nicht im
// Repo; nachgebildet nach Aufruf in main.cpp: P auf den Fehler, D geglaettet auf dem Messwert,
// kein I bei Stellgroesse 0 oder 1000.
#pragma once

#include "plant.h"

class OldController {
  public:
    double setpoint = 93;

    void step(double sensorC, bool brewing, double brewS) {
        ms_ += 200;
        if (ms_ % 400 == 0) {
            input_ = sensorC;
        }
        const bool enabled = !brewing || brewS >= 10;
        if (!enabled) {
            automatic_ = false;
            output_ = 0;
            return;
        }
        if (!automatic_) {
            automatic_ = true;
            sum_ = std::clamp(output_, 0.0, kIMax);
            last_ = input_;
            smoothD_ = 0;
        }
        if (ms_ % 1000 != 0) {
            return;
        }
        const double error = setpoint - input_;
        smoothD_ = kEma * (input_ - last_) + (1 - kEma) * smoothD_;
        last_ = input_;
        if (output_ > 0 && output_ < 1000) {
            sum_ = std::clamp(sum_ + kKp / kTn * error, 0.0, kIMax);
        }
        output_ = std::clamp(kKp * error + sum_ - kKp * kTv * smoothD_, 0.0, 1000.0);
    }

    /// Timer-Unterbrechung alle 10 ms, freilaufendes Fenster.
    bool tick() {
        const bool on = output_ > counter_;
        counter_ = counter_ + 10 >= 1000 ? 0 : counter_ + 10;
        return on;
    }
    double percent() const { return output_ / 10; }

  private:
    static constexpr double kKp = 62, kTn = 52, kTv = 11.5, kIMax = 55, kEma = 0.6;
    unsigned ms_ = 0;
    unsigned counter_ = 0;
    double input_ = 0, last_ = 0, smoothD_ = 0, sum_ = 0, output_ = 0;
    bool automatic_ = false;
};
