// Waermemodell: geschaetzte Bruehgruppe und Halteleistung.
#pragma once

#include "core/types.h"

namespace silvia {

class GroupModel {
  public:
    void init(float boilerC, float ambientC);
    void update(float boilerC, float tauMin, bool waterFlowing, float dtS);

    bool started() const { return started_; }
    float temp() const { return temp_; }

  private:
    bool started_ = false;
    float temp_ = 0;
};

/// Leistung, die den Boiler auf boilerC haelt, einschliesslich Aufwaermen der Gruppe. 0..60 %
float holdPower(const PlantModel& plant, float boilerC, float groupGapC, float tauMin);

} // namespace silvia
