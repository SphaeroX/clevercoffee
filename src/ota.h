// Firmware-Update in den freien Slot, mit Pruefung vor dem Umschalten und Rueckfall bei Fehlstart.
#pragma once

#include "esp_ota_ops.h"

#include <cstddef>
#include <cstdint>

namespace silvia::ota {

/// Bytes, die der erste write()-Aufruf mindestens enthalten muss (Kopf mit Projektname).
constexpr size_t kHeadSize = 288;

class Update {
  public:
    ~Update();
    /// Rueckgabe jeweils nullptr oder Fehlertext auf Deutsch.
    const char* begin(size_t size);
    const char* write(const uint8_t* data, size_t size);
    const char* finish();

  private:
    const esp_partition_t* slot_ = nullptr;
    esp_ota_handle_t handle_ = 0;
    size_t written_ = 0;
};

/// Bestaetigt ein frisches Image sofort. Vor jedem gewollten Neustart, sonst kaeme danach die alte Version zurueck.
void confirm();
/// Bestaetigt ein frisches Image, sobald alles laeuft; sonst nach drei Minuten Rueckkehr zur alten Version.
void selfTest(bool healthy);

} // namespace silvia::ota
