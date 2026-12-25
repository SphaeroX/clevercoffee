// Temperaturregelung fuer Bruehen und Dampf: Aufheizen, Halten, Durchwaermen, Bereit-Erkennung.
// Intern wird immer mit dem Rohwert geregelt, der Offset steckt im Sollwert. So springt beim
// Wechsel zwischen Bruehen und Dampf keine Regelgroesse.
#pragma once

#include "core/estimator.h"
#include "core/group.h"
#include "core/heatup.h"
#include "core/pid.h"
#include "core/types.h"

namespace silvia {

class Thermal {
  public:
    explicit Thermal(const Settings& settings);

    /// Nach jeder Aenderung der Einstellungen aufrufen; der Ausgang springt dabei nicht.
    void settingsChanged(const Settings& before);
    void measure(bool valid, float rawC, bool waterFlowing, float dtS);

    /// Letzter Stand vor dem Ausschalten; vor dem ersten measure() aufrufen.
    void recall(const Warmth& last) { last_ = last; }
    /// NaN, solange noch nichts gemessen wurde.
    Warmth warmth() const { return group_.started() ? Warmth{brewC(), group_.temp()} : Warmth{}; }

    bool valid() const { return valid_; }
    float slope() const { return estimator_.slope(); }
    float filteredRawC() const { return estimator_.temp(); }
    /// Korrigierte Temperatur (Sensor - Offset).
    float brewC() const { return estimator_.temp() - settings_.sensorOffsetC; }
    float groupC() const { return group_.temp(); }
    float groupGapC() const { return brewSetC() - group_.temp(); }
    /// Beim Einschalten war der Boiler schon fast auf Bruehtemperatur und ist seither nicht ausgekuehlt.
    /// Die geschaetzte Gruppe ist dann zu kalt, siehe GroupModel::init.
    bool startedWarm() const { return startedWarm_; }
    float brewSetC() const;
    /// Boiler-Sollwert einschliesslich Durchwaermzuschlag, in korrigierter Temperatur.
    float boilerSetC() const;
    float boilerSetRawC() const { return boilerSetC() + settings_.sensorOffsetC; }
    float holdPct() const;

    void enterBrew(bool fromStandby);
    /// Leistung im Bruehbetrieb. `drawing`: Bezug laeuft, `pumping`: Wasser fliesst gerade.
    float brew(bool drawing, bool pumping, float dtS);
    void enterSteam();
    float steam(float dtS);
    /// Nach dem Dampf wieder auf Bruehtemperatur?
    bool cooledDown() const;

    bool heatingUp() const { return brewHeat_.phase() != HeatUp::Phase::Done; }
    bool ready() const { return ready_; }
    void updateBrewReady(float dtS);
    void updateSteamReady();
    void clearReady();
    int etaS() const;

    const PidTerms& terms() const { return terms_; }
    bool takeLearnedCoast(float& coastS) { return brewHeat_.takeLearned(coastS); }

  private:
    float holdAt(const PlantModel& plant, float rawC) const;
    PidGains steamGains() const;

    const Settings& settings_;
    TempEstimator estimator_;
    GroupModel group_;
    Warmth last_;
    HeatUp brewHeat_{8};
    HeatUp steamHeat_{4};
    Pid brewPid_;
    Pid steamPid_;
    PidTerms terms_;
    bool valid_ = false;
    bool startedWarm_ = false;
    bool steamDrawn_ = false;   // Dampfentnahme erkannt, es wird voll nachgeheizt
    float invalidS_ = 0;
    float recoverS_ = 0;        // so lange darf die Erholung nach einem Bezug noch dauern
    float learnedIntegral_ = 0; // Abweichung der wahren Halteleistung vom Modell
    bool ready_ = false;
    float readyS_ = 0;
    float unreadyS_ = 0;
};

} // namespace silvia
