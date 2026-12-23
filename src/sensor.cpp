#include "sensor.h"

#include "board.h"
#include "logic/sensor_codec.h"
#include "sensor_driver.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace silvia::sensor {

namespace {

const Driver* s_driver = nullptr;
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
bool s_hasValue = false;
float s_celsius = 0;
uint32_t s_takenMs = 0;

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void sensorTask(void*) {
    SampleFilter filter(s_driver->minC, s_driver->maxC, s_driver->rejectPowerOn85);
    s_driver->begin(board::kTempSensor);
    for (;;) {
        const std::optional<float> value = s_driver->measure();
        const uint32_t now = nowMs();
        const bool good = value && filter.accept(*value, now);

        taskENTER_CRITICAL(&s_lock);
        if (good) {
            s_hasValue = true;
            s_celsius = *value;
            s_takenMs = now;
        } else if (s_hasValue && now - s_takenMs > s_driver->maxAgeMs) {
            s_hasValue = false;
        }
        const bool lost = !s_hasValue;
        taskEXIT_CRITICAL(&s_lock);

        // Nach einem Ausfall muss sich der Sensor erst wieder mit mehreren stimmigen Werten bewaehren.
        if (lost && !value) filter.reset();
    }
}

} // namespace

void begin(SensorType type) {
    s_driver = type == SensorType::Ds18b20 ? &kDs18b20 : &kTsic306;
    const BaseType_t ok = xTaskCreatePinnedToCore(sensorTask, "sensor", 3072, nullptr, board::kPrioSensor, nullptr, board::kControlCore);
    ESP_ERROR_CHECK(ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

Sample read() {
    const uint32_t now = nowMs();
    taskENTER_CRITICAL(&s_lock);
    const bool fresh = s_hasValue && static_cast<int32_t>(now - s_takenMs) <= static_cast<int32_t>(s_driver->maxAgeMs);
    const Sample sample{.valid = fresh, .celsius = fresh ? s_celsius : 0.0f};
    taskEXIT_CRITICAL(&s_lock);
    return sample;
}

} // namespace silvia::sensor
