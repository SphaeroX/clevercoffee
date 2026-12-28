// TSIC306: sendet von selbst zehnmal pro Sekunde, Empfang ueber RMT ohne CPU-Last.
#include "logic/sensor_codec.h"
#include "sensor_driver.h"

#include "driver/rmt_rx.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace silvia::sensor {

namespace {

constexpr uint32_t kIdleNs = 500'000;     // laenger als jede High-Phase im Telegramm, kuerzer als die Pause danach
constexpr uint32_t kGlitchNs = 1'500;
constexpr TickType_t kTimeout = pdMS_TO_TICKS(500);

rmt_channel_handle_t s_channel = nullptr;
rmt_symbol_word_t s_symbols[64];
size_t s_received = 0;
TaskHandle_t s_waiter = nullptr;
bool s_armed = false;

bool onReceived(rmt_channel_handle_t, const rmt_rx_done_event_data_t* event, void*) {
    s_received = event->num_symbols;
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_waiter, &woken);
    return woken == pdTRUE;
}

void begin(gpio_num_t pin) {
    s_waiter = xTaskGetCurrentTaskHandle();
    const rmt_rx_channel_config_t config = {
        .gpio_num = pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1'000'000,
        .mem_block_symbols = 64,
        .intr_priority = 0,
        .flags = {},
    };
    ESP_ERROR_CHECK(rmt_new_rx_channel(&config, &s_channel));
    ESP_ERROR_CHECK(gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY));
    const rmt_rx_event_callbacks_t callbacks = {.on_recv_done = onReceived};
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(s_channel, &callbacks, nullptr));
    ESP_ERROR_CHECK(rmt_enable(s_channel));
}

std::optional<float> measure() {
    if (!s_armed) {
        const rmt_receive_config_t config = {.signal_range_min_ns = kGlitchNs, .signal_range_max_ns = kIdleNs, .flags = {}};
        s_armed = rmt_receive(s_channel, s_symbols, sizeof s_symbols, &config) == ESP_OK;
        if (!s_armed) {
            vTaskDelay(kTimeout);
            return std::nullopt;
        }
    }
    if (ulTaskNotifyTake(pdTRUE, kTimeout) == 0) return std::nullopt;   // kein Signal, Empfang bleibt scharf
    s_armed = false;

    uint16_t low[kZacPulses];
    size_t count = 0;
    for (size_t i = 0; i < s_received; ++i) {
        const rmt_symbol_word_t& symbol = s_symbols[i];
        const struct {
            uint16_t level, duration;
        } halves[] = {{symbol.level0, symbol.duration0}, {symbol.level1, symbol.duration1}};
        for (const auto& half : halves) {
            if (half.level || !half.duration) continue;
            if (count == kZacPulses) return std::nullopt;
            low[count++] = half.duration;
        }
    }
    return decodeTsic306(low, count);
}

} // namespace

const Driver kTsic306{
    .minC = 0,
    .maxC = 150,
    .maxAgeMs = 1000,
    .rejectPowerOn85 = false,
    .begin = begin,
    .measure = measure,
};

} // namespace silvia::sensor
