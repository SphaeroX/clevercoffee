// Gewicht im Bezug: Ruhewert, Fluss, Stoerungen (Tara, Tasse), Hochrechnung bei Funkausfall.
#pragma once

namespace silvia {

class ShotWeight {
  public:
    void begin(bool tareRequested);
    /// Nach dem Pumpenstopp: ohne Messwert wird nicht mehr hochgerechnet.
    void pumpStopped() { pumping_ = false; }
    void update(bool valid, float weightG, float dtS);

    /// Ruhewert steht, das Gewicht ist brauchbar (gemessen oder kurz ueberbrueckt).
    bool live() const { return haveBase_ && gapS_ < kLostS; }
    /// Verbindung verloren, aber ein Fluss zum Hochrechnen ist bekannt.
    bool extrapolating() const { return haveBase_ && gapS_ >= kLostS && flow_ >= kMinFlow; }
    bool findingBase() const { return !haveBase_ && timeS_ <= kBaseWindowS; }
    /// Es tropft nichts mehr: seit kStillS kein messbarer Fluss.
    bool settled() const { return stillS_ >= kStillS; }
    /// Gewicht, das nach einem Stopp in diesem Moment in der Tasse landet.
    float gramsAfterStop(float lagS) const;
    /// Fluss, mit dem gramsAfterStop rechnet.
    float stopFlow() const;
    /// true, wenn seit begin() eine Tasse bewegt oder die Waage gestoert wurde.
    bool disturbed() const { return disturbed_; }

    float grams() const { return grams_; }
    float flow() const { return flow_; }

  private:
    static constexpr float kLostS = 2;
    static constexpr float kBaseWindowS = 3; // laenger wird nie auf Ruhe gewartet; vorher tropft kein Kaffee
    static constexpr float kMinFlow = 0.2f;
    static constexpr float kStillS = 1;

    void findBase(float weightG, float dtS);

    bool tare_ = false;
    bool pumping_ = true;
    bool haveBase_ = false;
    bool disturbed_ = false;
    float timeS_ = 0;
    float base_ = 0;
    float firstG_ = 0;
    float stableS_ = -1;   // < 0: noch kein Messwert
    float gapS_ = 0;
    float absorbS_ = 0;
    float grams_ = 0;
    float smooth_ = 0;
    float flow_ = 0;
    float stillS_ = 0;
};

} // namespace silvia
