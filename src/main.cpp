// Startreihenfolge: Ausgaenge sicher, Regelung laeuft, erst danach Netzwerk, Bluetooth und Display.
#include "board.h"
#include "control.h"
#include "display.h"
#include "ota.h"
#include "outputs.h"
#include "scale/scale.h"
#include "sensor.h"
#include "store.h"
#include "switches.h"
#include "system.h"
#include "web_server.h"
#include "wifi.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <memory>

using namespace silvia;

namespace {

constexpr char kTag[] = "main";
constexpr TickType_t kNetPeriod = pdMS_TO_TICKS(500);

void networkTask(void* arg) {
    const std::unique_ptr<store::Boot> boot(static_cast<store::Boot*>(arg));
    if (!scale::begin()) ESP_LOGW(kTag, "Bluetooth nicht verfuegbar, Betrieb ohne Waage");
    wifi::begin(boot->config.hostname);
    const bool web = web_server::begin(boot->config.hostname, std::move(boot->notes));
    if (!web) ESP_LOGE(kTag, "Webserver nicht gestartet");

    control::Health last;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        wifi::poll();
        web_server::push();

        const control::Health health = control::health();
        const bool running = health.steps != last.steps;
        if (health.missedDeadlines != last.missedDeadlines) {
            ESP_LOGW(kTag, "Regeltakt verfehlt: %lu von %lu, laengster Schritt %lu us", static_cast<unsigned long>(health.missedDeadlines),
                     static_cast<unsigned long>(health.steps), static_cast<unsigned long>(health.maxStepUs));
        }
        ota::selfTest(web && running);
        last = health;
        if (xTaskDelayUntil(&wake, kNetPeriod) != pdTRUE) wake = xTaskGetTickCount();
    }
}

} // namespace

extern "C" void app_main() {
    auto boot = std::make_unique<store::Boot>(store::load());
    const HardwareConfig hw = boot->config.machine.hw;
    switches::begin(hw);
    outputs::begin(hw);
    sensor::begin(hw.sensor);
    vTaskDelay(pdMS_TO_TICKS(60));   // Schalterstellungen sind danach entprellt bekannt
    control::begin(boot->config, system::freshPowerOn(), boot->warmth);
    store::begin();
    ESP_LOGI(kTag, "Regelung laeuft, Neustartgrund: %s", system::resetReason());

    if (boot->config.displayEnabled) display::begin(boot->config.display);
    if (xTaskCreatePinnedToCore(networkTask, "net", 6144, boot.get(), board::kPrioNetwork, nullptr, board::kNetCore) == pdPASS) {
        boot.release();
    }
}
