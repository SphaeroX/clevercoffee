// Ueberwachung von Heizung und Sensor, unabhaengig vom Reglerzustand.
#pragma once

#include "core/types.h"

namespace silvia {

constexpr float kOverTempC = 145;
/// Darunter darf ein Fehler durch zu viel Hitze quittiert werden.
constexpr float kOverTempClearC = 130;
/// Steigt der Boiler schneller, heizt ein klebendes Relais noch (K/s).
constexpr float kStuckClearSlope = 0.05f;
constexpr float kSensorTimeoutS = 5;

class Guard {
  public:
    struct Input {
        bool tempValid;
        float rawC;          // ungefilterter Sensorwert, ohne Offset
        float slope;         // K/s
        float heaterPct;     // im letzten Schritt ausgegebene Leistung
        bool waterFlowing;   // Bezug oder Spuelen
        bool steaming;       // Dampfbetrieb nahe der Zieltemperatur
        float dtS;
    };

    Fault update(const Input& in);
    /// Nach dem Quittieren von vorn beginnen.
    void reset();

  private:
    bool heaterDead(const Input& in);
    bool heaterStuckOn(const Input& in);

    float invalidS_ = 0;
    float fullPowerS_ = 0;
    float noHeatS_ = 0;     // Vollast-Sekunden ohne sichtbare Wirkung
    bool wasSteaming_ = false;
    float drawHoldS_ = 0;
    float offS_ = 0;
    float offMinC_ = 0;
    float slope_ = 0;
};

} // namespace silvia
