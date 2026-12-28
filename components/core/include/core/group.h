// Waermemodell der Silvia: Boiler und Bruehgruppe als zwei gekoppelte Massen.
#pragma once

#include "core/types.h"

namespace silvia {

/// Temperatur, auf der sich die Gruppe bei konstantem Boiler einpendelt. Sie strahlt Waerme ab
/// und bleibt darum immer kuehler als der Boiler.
float groupRestC(float boilerC, float ambientC);

class GroupModel {
  public:
    /// `groupC`: bekannte Temperatur; NaN = unbekannt, dann vorsichtig geschaetzt.
    void init(float boilerC, float ambientC, float groupC);
    void update(float boilerC, float ambientC, bool waterFlowing, float dtS);

    bool started() const { return started_; }
    /// false: Der Boiler war beim ersten Messwert schon warm und es gab keinen gemerkten Stand. Wird wahr,
    /// sobald die anfaengliche Annahme keine Rolle mehr spielt.
    bool known() const { return known_; }
    float temp() const { return temp_; }

  private:
    bool started_ = false;
    bool known_ = false;
    float ageS_ = 0;
    float temp_ = 0;
};

/// Ein Zeitschritt beider Massen bei gegebener Heizleistung.
void stepHeat(Warmth& now, const PlantModel& plant, float heaterPct, float dtS);

/// Gruppe nach einer Pause ohne Heizung: Aus `last` und der Abkuehlung des Boilers bis auf boilerC ergibt sich,
/// wie lange die Maschine aus war. NaN, wenn `last` unbrauchbar ist.
float groupAfterPause(const Warmth& last, float boilerC, const PlantModel& plant);

/// Leistung, die den Boiler auf boilerC haelt. `groupMissingK`: so viel fehlt der Gruppe bis zu ihrer
/// Ruhetemperatur; negativ, wenn sie waermer ist und selbst den Boiler heizt. 0..60 %
float holdPower(const PlantModel& plant, float boilerC, float groupMissingK);

} // namespace silvia
