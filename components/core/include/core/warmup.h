// Zeitoptimales Durchwaermen: Der Boiler wird ueber die Bruehtemperatur hinaus geheizt und genau dann
// losgelassen, wenn er beim Abkuehlen auf Bruehtemperatur die Gruppe fertig warm hinterlaesst.
#pragma once

#include "core/types.h"

namespace silvia {

/// Hoechste Boilertemperatur beim Durchwaermen.
constexpr float kWarmupMaxC = 115;
/// So viel darf der Gruppe bis zu ihrer Ruhetemperatur fehlen, damit sie als durchgewaermt gilt.
constexpr float kGroupReadyK = 2;

class Warmup {
  public:
    /// Charge: Boiler ueber Bruehtemperatur. Release: Heizung aus, Boiler gibt seinen Ueberschuss an die Gruppe ab.
    enum class Stage { Charge, Release, Hold };

    /// Zu Beginn und nach jeder Unterbrechung.
    void begin(const Warmth& now, float setC, const PlantModel& plant, bool groupKnown);
    /// Einmal je Schritt, `now` mit der voraussichtlichen Boilertemperatur (Sensorverzug eingerechnet).
    /// `coastS`: So lange haelt die Heizung den Boiler nach dem Loslassen noch, bis der Sensor nachkommt.
    /// `settled`: Der Messwert stuerzt nicht gerade durch kaltes Wasser ab. Sonst bleibt Release, wie es ist.
    void update(const Warmth& now, float setC, const PlantModel& plant, bool groupKnown, float coastS, bool settled);

    /// Boiler auf Bruehtemperatur lassen, auch wenn die Gruppe noch kalt ist.
    void stop() { stage_ = Stage::Hold; }

    Stage stage() const { return stage_; }

  private:
    Stage stage_ = Stage::Hold;
};

/// Restzeit, bis Boiler und Gruppe zusammen fertig sind.
float warmupTimeS(Warmth now, Warmup::Stage stage, float setC, const PlantModel& plant);

} // namespace silvia
