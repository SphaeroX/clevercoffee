// Aufheizen: volle Leistung, rechtzeitig abschalten, ausrollen lassen, an den PID uebergeben.
#pragma once

namespace silvia {

class HeatUp {
  public:
    enum class Phase { Full, Coast, Done };

    struct Input {
        float tempC, slope, setC;
        float holdPct;       // Leistung waehrend des Ausrollens
        float gain;          // K/s je Prozent
        float coastS;
        float delayS;        // gemessene Verzoegerung der Strecke
        float dtS;
    };

    explicit HeatUp(float startBelowK) : startBelowK_(startBelowK) {}

    bool needed(float tempC, float setC) const { return setC - tempC > startBelowK_; }
    /// Heizt nur dann mit voller Leistung, wenn es noetig ist.
    void begin(float tempC, float setC);
    /// Um so viel steigt die Temperatur noch, wenn die Heizung jetzt ausgeht.
    float ahead(const Input& in) const;
    /// Ebenso, aber gleich nach dem Abschalten zaehlt weiter, was der Sensor noch nicht zeigt. Eher zu hoch als zu tief.
    float aheadAfterCut(const Input& in) const;
    /// Volle Leistung vorzeitig beenden; der Boiler laeuft damit voraussichtlich bis peakC.
    void cut(const Input& in, float peakC);
    /// Ab hier nur noch ausrollen lassen; geheizt wurde schon ausserhalb.
    void coast(float tempC, float setC);
    /// In jedem Schritt aufrufen. Stellgroesse in Phase Full und Coast; in Phase Done gilt der PID,
    /// hier wird dann nur noch das Ueberschwingen beobachtet.
    float step(const Input& in);
    /// Abbruch, die Heizung ist aus.
    void stop() {
        phase_ = Phase::Done;
        learning_ = false;
    }
    /// Bezug, Wasserentnahme o. Ae.: aus diesem Aufheizen wird nicht gelernt.
    void disturb() { learning_ = false; }

    Phase phase() const { return phase_; }
    /// Einmalig true, wenn ein ungestoerter Kaltstart ausgewertet ist; liefert den neuen coastS.
    bool takeLearned(float& coastS);

  private:
    void watchPeak(const Input& in);
    /// Waerme, die schon im Boiler steckt, aber noch nicht gemessen ist.
    float unseen(const Input& in) const;

    float startBelowK_;
    Phase phase_ = Phase::Done;
    float startC_ = 0;
    float heatedS_ = 0;
    float sinceCutS_ = 0;
    bool learning_ = false;
    bool learned_ = false;
    float setAtCut_ = 0;
    float slopeAtCut_ = 0;
    float coastAtCut_ = 0;
    float peak_ = 0;
    float newCoast_ = 0;
};

} // namespace silvia
