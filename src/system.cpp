#include "system.h"

#include "board.h"
#include "outputs.h"
#include "store.h"

#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <atomic>

namespace silvia::system {

const char* resetReason() {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "Eingeschaltet";
    case ESP_RST_EXT: return "Reset-Taste";
    case ESP_RST_SW: return "Geplanter Neustart";
    case ESP_RST_PANIC: return "Absturz";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "Watchdog";
    case ESP_RST_BROWNOUT: return "Unterspannung";
    default: return "Unbekannt";
    }
}

bool freshPowerOn() {
    return esp_reset_reason() == ESP_RST_POWERON;
}

void restartSoon() {
    static std::atomic<bool> scheduled{false};
    if (scheduled.exchange(true)) return;
    outputs::lockOff();
    const auto task = [](void*) {
        vTaskDelay(pdMS_TO_TICKS(700));
        store::flush();
        esp_restart();
    };
    if (xTaskCreatePinnedToCore(task, "restart", 5120, nullptr, board::kPrioNetwork, nullptr, board::kNetCore) != pdPASS) esp_restart();
}

} // namespace silvia::system
