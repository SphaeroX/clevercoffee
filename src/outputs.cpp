#include "outputs.h"

#include "board.h"
#include "core/modulator.h"
#include "switches.h"

#include "esp_attr.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_struct.h"

namespace silvia::outputs {

namespace {

struct Pin {
    gpio_num_t gpio;
    bool activeHigh;
};

Pin s_heater{board::kHeater, true};
Pin s_pump{board::kPump, true};
Pin s_valve{board::kValve, true};
bool s_enabled = false;

// Registermasken fuer den Aus-Zustand, auch bei abgeschaltetem Flash-Cache lesbar.
DRAM_ATTR uint32_t s_offHigh = 0;
DRAM_ATTR uint32_t s_offLow = 0;

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
Modulator s_modulator;
bool s_wantPump = false;
bool s_wantValve = false;
bool s_locked = false;

void IRAM_ATTR allOffNow() {
    GPIO.out_w1ts = s_offHigh;
    GPIO.out_w1tc = s_offLow;
}

void write(const Pin& pin, bool on) {
    if (s_enabled) gpio_set_level(pin.gpio, on == pin.activeHigh);
}

void setupPin(const Pin& pin) {
    gpio_set_level(pin.gpio, !pin.activeHigh);
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << pin.gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
    (pin.activeHigh ? s_offLow : s_offHigh) |= 1UL << pin.gpio;
}

void outputTask(void*) {
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(kTickMs));
        esp_task_wdt_reset();
        switches::sample();

        taskENTER_CRITICAL(&s_lock);
        const bool heater = s_modulator.tick() && !s_locked;
        const bool alive = !s_modulator.deadman() && !s_locked;
        const bool valve = alive && s_wantValve;
        const bool pump = valve && s_wantPump;   // nie gegen ein geschlossenes Ventil pumpen
        taskEXIT_CRITICAL(&s_lock);

        write(s_heater, heater && alive);
        write(s_pump, pump);
        write(s_valve, valve);
    }
}

} // namespace

void begin(const HardwareConfig& hw) {
    s_heater.activeHigh = hw.heaterActiveHigh;
    s_pump.activeHigh = hw.pumpActiveHigh;
    s_valve.activeHigh = hw.valveActiveHigh;
    if (hw.confirmed) {
        setupPin(s_heater);
        setupPin(s_pump);
        setupPin(s_valve);
        s_enabled = true;
        ESP_ERROR_CHECK(esp_register_shutdown_handler(lockOff));
    }
    const BaseType_t ok = xTaskCreatePinnedToCore(outputTask, "outputs", 3072, nullptr, board::kPrioOutputs, nullptr, board::kControlCore);
    ESP_ERROR_CHECK(ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

void set(const Outputs& wanted, LampMode lamp) {
    taskENTER_CRITICAL(&s_lock);
    if (!s_locked) {
        s_modulator.set(wanted.heaterPct, wanted.pattern, lamp);
        s_wantPump = wanted.pump;
        s_wantValve = wanted.valve;
    }
    taskEXIT_CRITICAL(&s_lock);
}

void lockOff() {
    taskENTER_CRITICAL(&s_lock);
    s_locked = true;
    s_modulator.off();
    s_wantPump = false;
    s_wantValve = false;
    taskEXIT_CRITICAL(&s_lock);
    allOffNow();
    // Ein gerade laufender Ausgabetakt kann noch den alten Wert schreiben; danach ist die Sperre wirksam.
    vTaskDelay(pdMS_TO_TICKS(2 * kTickMs));
    allOffNow();
}

void unlock() {
    taskENTER_CRITICAL(&s_lock);
    s_locked = false;
    taskEXIT_CRITICAL(&s_lock);
}

} // namespace silvia::outputs

// Bei einem Absturz gehen alle Ausgaenge aus, bevor die Fehlerausgabe auf der seriellen Schnittstelle beginnt.
extern "C" void __real_esp_panic_handler(void* info);
extern "C" void IRAM_ATTR __wrap_esp_panic_handler(void* info) {
    silvia::outputs::allOffNow();
    __real_esp_panic_handler(info);
}
