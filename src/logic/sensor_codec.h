// Dekoder und Plausibilitaetspruefung der Temperatursensoren, ohne Hardwarezugriff.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace silvia {

/// TSIC306, ZACwire: zwei Pakete aus Startbit, 8 Datenbits (MSB zuerst) und gerader Paritaet.
/// Jedes Bit beginnt mit einer fallenden Flanke: Start 50 %, "1" 25 %, "0" 75 % der Bitzeit low.
/// `lowUs` sind die Laengen aller Low-Pulse eines Telegramms.
constexpr size_t kZacPulses = 20;
std::optional<float> decodeTsic306(const uint16_t* lowUs, size_t count);

uint8_t crc8Maxim(const uint8_t* data, size_t size);
/// Marke in den Alarmregistern TH und TL, vor jeder Messung geschrieben. Nach einem Spannungseinbruch stehen dort
/// wieder die EEPROM-Werte (ab Werk 4B 46), und die 85,0 im Messregister ist nur der Einschaltwert.
constexpr uint8_t kDsMarkHigh = 0x55;
constexpr uint8_t kDsMarkLow = 0x2A;
/// Neun Bytes Scratchpad; prueft CRC, Festbits und die Marke.
std::optional<float> decodeDs18b20(const uint8_t scratchpad[9]);

/// Laesst nur Werte durch, die im Messbereich liegen und physikalisch zum Vorgaenger passen.
class SampleFilter {
  public:
    SampleFilter(float minC, float maxC, bool rejectPowerOn85) : min_(minC), max_(maxC), reject85_(rejectPowerOn85) {}

    /// true = Wert uebernehmen. Nach reset() sind mehrere stimmige Messungen noetig.
    bool accept(float celsius, uint32_t nowMs);
    void reset();

  private:
    static bool plausibleStep(float from, float to, uint32_t elapsedMs);

    float min_, max_;
    bool reject85_;
    bool locked_ = false;
    float last_ = 0;
    uint32_t lastMs_ = 0;
    float candidate_ = 0;
    uint32_t candidateMs_ = 0;
    int candidates_ = 0;
};

} // namespace silvia
