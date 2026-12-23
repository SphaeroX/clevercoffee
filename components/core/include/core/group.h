// Waermemodell: geschaetzte Bruehgruppe und Halteleistung.
#pragma once

#include "core/types.h"

namespace silvia {

class GroupModel {
  public:
    /// `groupC`: bekannte Temperatur; NaN = unbekannt, dann vorsichtig geschaetzt.
    void init(float boilerC, float ambientC, float groupC);
    void update(float boilerC, float tauMin, bool waterFlowing, float dtS);

    bool started() const { return started_; }
    float temp() const { return temp_; }

  private:
    bool started_ = false;
    float temp_ = 0;
};

/// Gruppe nach einer Pause ohne Heizung: Aus `last` und der Abkuehlung des Boilers bis auf boilerC ergibt sich,
/// wie lange die Maschine aus war. NaN, wenn `last` unbrauchbar ist.
float groupAfterPause(const Warmth& last, float boilerC, const PlantModel& plant, float tauMin);

/// Leistung, die den Boiler auf boilerC haelt, einschliesslich Aufwaermen der Gruppe. 0..60 %
float holdPower(const PlantModel& plant, float boilerC, float groupGapC, float tauMin);

} // namespace silvia
