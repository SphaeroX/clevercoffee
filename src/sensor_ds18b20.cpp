// DS18B20 am 1-Wire-Bus, ein Sensor. Nur die zeitkritischen Mikrosekunden eines Bits sperren Interrupts.
#include "logic/sensor_codec.h"
#include "sensor_driver.h"

#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace silvia::sensor {

namespace {

constexpr uint8_t kSkipRom = 0xCC;
constexpr uint8_t kConvert = 0x44;
constexpr uint8_t kReadScratchpad = 0xBE;
constexpr uint8_t kWriteScratchpad = 0x4E;
constexpr uint8_t kConfig12Bit = 0x7F;
constexpr TickType_t kConversion = pdMS_TO_TICKS(760);

gpio_num_t s_pin = GPIO_NUM_NC;
portMUX_TYPE s_bus = portMUX_INITIALIZER_UNLOCKED;

bool reset() {
    gpio_set_level(s_pin, 0);
    esp_rom_delay_us(500);
    taskENTER_CRITICAL(&s_bus);
    gpio_set_level(s_pin, 1);
    esp_rom_delay_us(70);
    const bool present = gpio_get_level(s_pin) == 0;
    taskEXIT_CRITICAL(&s_bus);
    esp_rom_delay_us(430);
    return present && gpio_get_level(s_pin) == 1;
}

void writeBit(bool bit) {
    taskENTER_CRITICAL(&s_bus);
    gpio_set_level(s_pin, 0);
    esp_rom_delay_us(bit ? 6 : 65);
    gpio_set_level(s_pin, 1);
    taskEXIT_CRITICAL(&s_bus);
    esp_rom_delay_us(bit ? 64 : 5);
}

bool readBit() {
    taskENTER_CRITICAL(&s_bus);
    gpio_set_level(s_pin, 0);
    esp_rom_delay_us(3);
    gpio_set_level(s_pin, 1);
    esp_rom_delay_us(9);
    const bool bit = gpio_get_level(s_pin) != 0;
    taskEXIT_CRITICAL(&s_bus);
    esp_rom_delay_us(55);
    return bit;
}

void writeByte(uint8_t value) {
    for (int i = 0; i < 8; ++i) writeBit(value >> i & 1);
}

uint8_t readByte() {
    uint8_t value = 0;
    for (int i = 0; i < 8; ++i) value = static_cast<uint8_t>(value | readBit() << i);
    return value;
}

void begin(gpio_num_t pin) {
    s_pin = pin;
    gpio_set_level(pin, 1);
    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&config));
}

std::optional<float> measure() {
    if (!reset()) {
        vTaskDelay(pdMS_TO_TICKS(200));
        return std::nullopt;
    }
    // Marke und Aufloesung jedes Mal mitschreiben: Nach einem Spannungseinbruch gilt wieder das EEPROM,
    // und die fehlende Marke verraet den Einschaltwert 85,0.
    writeByte(kSkipRom);
    writeByte(kWriteScratchpad);
    writeByte(kDsMarkHigh);
    writeByte(kDsMarkLow);
    writeByte(kConfig12Bit);
    if (!reset()) return std::nullopt;
    writeByte(kSkipRom);
    writeByte(kConvert);
    vTaskDelay(kConversion);

    if (!reset()) return std::nullopt;
    writeByte(kSkipRom);
    writeByte(kReadScratchpad);
    uint8_t scratchpad[9];
    for (uint8_t& byte : scratchpad) byte = readByte();
    return decodeDs18b20(scratchpad);
}

} // namespace

const Driver kDs18b20{
    .minC = 0,
    .maxC = 125,
    .maxAgeMs = 2500,
    .rejectPowerOn85 = true,
    .begin = begin,
    .measure = measure,
};

} // namespace silvia::sensor
