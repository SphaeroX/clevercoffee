#include "switches.h"

#include "board.h"
#include "logic/debouncer.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

namespace silvia::switches {

namespace {

struct Input {
    gpio_num_t gpio;
    SwitchConfig config;
    Debouncer debouncer;
};

Input s_brew{board::kBrewSwitch, {}, {}};
Input s_steam{board::kSteamSwitch, {}, {}};
Input s_power{board::kPowerSwitch, {}, {}};
portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

void setup(Input& input, const SwitchConfig& config) {
    input.config = config;
    if (!config.enabled) return;
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << input.gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
}

void sampleOne(Input& input, uint32_t now) {
    if (!input.config.enabled) return;
    const bool level = gpio_get_level(input.gpio) != 0;
    input.debouncer.sample(level != input.config.normallyClosed, now);
}

} // namespace

void begin(const HardwareConfig& hw) {
    setup(s_brew, hw.brew);
    setup(s_steam, hw.steam);
    setup(s_power, hw.power);
}

void sample() {
    const auto now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    taskENTER_CRITICAL(&s_lock);
    sampleOne(s_brew, now);
    sampleOne(s_steam, now);
    sampleOne(s_power, now);
    taskEXIT_CRITICAL(&s_lock);
}

State take() {
    taskENTER_CRITICAL(&s_lock);
    const State state{
        .brew = s_brew.config.enabled && s_brew.debouncer.take(),
        .steam = s_steam.config.enabled && s_steam.debouncer.take(),
        .power = s_power.config.enabled && s_power.debouncer.take(),
    };
    taskEXIT_CRITICAL(&s_lock);
    return state;
}

} // namespace silvia::switches
