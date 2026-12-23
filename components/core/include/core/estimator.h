// Temperatur und Steigung aus dem verrauschten, gestuften Sensorwert (Beobachter 2. Ordnung).
#pragma once

namespace silvia {

class TempEstimator {
  public:
    /// Naechster Messwert beginnt neu, z. B. nach laengerem Sensorausfall.
    void reset() { started_ = false; }
    void update(float measuredC, float dtS);

    bool started() const { return started_; }
    float temp() const { return temp_; }
    float slope() const { return slope_; } // K/s

  private:
    bool started_ = false;
    float temp_ = 0;
    float slope_ = 0;
};

} // namespace silvia
