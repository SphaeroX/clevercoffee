#include "display.h"

#include "board.h"
#include "control.h"
#include "font5x7.h"
#include "wifi.h"

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace silvia::display {

namespace {

constexpr char kTag[] = "display";
constexpr int kWidth = 128;
constexpr int kPages = 8;
constexpr int kTimeoutMs = 50;
constexpr int kMaxErrors = 3;
constexpr uint32_t kDimAfterMs = 600000;   // zehn Minuten nach dem Ausschalten dunkel

class Canvas {
  public:
    void clear() { std::memset(pixels_, 0, sizeof pixels_); }
    const uint8_t* page(int index) const { return pixels_[index]; }

    /// UTF-8-Text; unterstuetzt ASCII, Gradzeichen und kleine Umlaute. Rueckgabe: Breite in Pixeln.
    int text(int x, int y, const char* utf8, int scale = 1, bool draw = true) {
        int width = 0;
        for (const auto* p = reinterpret_cast<const uint8_t*>(utf8); *p; ++p) {
            int glyph = *p - kFirstGlyph;
            if (*p == 0xC2 && p[1] == 0xB0) glyph = kDegreeGlyph;
            if (*p == 0xC3 && p[1] == 0xA4) glyph = kAeGlyph;
            if (*p == 0xC3 && p[1] == 0xB6) glyph = kOeGlyph;
            if (*p == 0xC3 && p[1] == 0xBC) glyph = kUeGlyph;
            if (*p >= 0x80) {
                if (glyph < kDegreeGlyph || glyph > kUeGlyph || !p[1]) continue;
                ++p;
            } else if (glyph < 0 || glyph >= kDegreeGlyph) {
                continue;
            }
            if (draw) character(x + width, y, kFont[glyph], scale);
            width += 6 * scale;
        }
        return width ? width - scale : 0;
    }
    void centered(int y, const char* utf8, int scale = 1) { text((kWidth - text(0, 0, utf8, scale, false)) / 2, y, utf8, scale); }

  private:
    void character(int x, int y, const uint8_t (&columns)[5], int scale) {
        for (int c = 0; c < 5; ++c) {
            for (int r = 0; r < 8; ++r) {
                if (!(columns[c] >> r & 1)) continue;
                for (int dx = 0; dx < scale; ++dx) {
                    for (int dy = 0; dy < scale; ++dy) set(x + c * scale + dx, y + r * scale + dy);
                }
            }
        }
    }
    void set(int x, int y) {
        if (x >= 0 && x < kWidth && y >= 0 && y < kPages * 8) pixels_[y / 8][x] |= static_cast<uint8_t>(1 << (y % 8));
    }

    uint8_t pixels_[kPages][kWidth] = {};
};

/// Bedient beide Controller im gemeinsamen Seitenmodus; der SH1106 hat 132 Spalten, sichtbar ab Spalte 2.
class Panel {
  public:
    bool open(DisplayType type) {
        columnOffset_ = type == DisplayType::Sh1106 ? 2 : 0;
        if (!linesIdle()) {
            ESP_LOGW(kTag, "I2C-Bus blockiert, Betrieb ohne Display");
            return false;
        }
        i2c_master_bus_config_t bus{};
        bus.i2c_port = -1;
        bus.sda_io_num = board::kI2cSda;
        bus.scl_io_num = board::kI2cScl;
        bus.clk_source = I2C_CLK_SRC_DEFAULT;
        bus.glitch_ignore_cnt = 7;
        bus.flags.enable_internal_pullup = true;
        if (i2c_new_master_bus(&bus, &bus_) != ESP_OK) return false;
        for (const uint16_t address : {0x3C, 0x3D}) {
            if (i2c_master_probe(bus_, address, kTimeoutMs) != ESP_OK) continue;
            i2c_device_config_t device{};
            device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
            device.device_address = address;
            device.scl_speed_hz = 400000;
            if (i2c_master_bus_add_device(bus_, &device, &device_) == ESP_OK && configure()) {
                ESP_LOGI(kTag, "Display auf 0x%02X", address);
                return true;
            }
        }
        ESP_LOGI(kTag, "Kein Display gefunden");
        close();
        return false;
    }

    void close() {
        if (device_) i2c_master_bus_rm_device(device_);
        if (bus_) i2c_del_master_bus(bus_);
        device_ = nullptr;
        bus_ = nullptr;
    }

    bool power(bool on) {
        const uint8_t command[] = {0x00, static_cast<uint8_t>(on ? 0xAF : 0xAE)};
        return send(command, sizeof command);
    }

    bool show(const Canvas& canvas) {
        for (int page = 0; page < kPages; ++page) {
            const uint8_t cursor[] = {0x00, static_cast<uint8_t>(0xB0 | page), static_cast<uint8_t>(columnOffset_ & 0x0F), 0x10};
            uint8_t data[1 + kWidth];
            data[0] = 0x40;
            std::memcpy(data + 1, canvas.page(page), kWidth);
            if (!send(cursor, sizeof cursor) || !send(data, sizeof data)) return false;
        }
        return true;
    }

  private:
    /// Haelt ein defektes Display eine Leitung auf Masse, wird der Bus gar nicht erst benutzt.
    static bool linesIdle() {
        const gpio_config_t config = {
            .pin_bit_mask = 1ULL << board::kI2cSda | 1ULL << board::kI2cScl,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&config);
        esp_rom_delay_us(100);
        return gpio_get_level(board::kI2cSda) && gpio_get_level(board::kI2cScl);
    }

    bool configure() {
        static constexpr uint8_t init[] = {
            0x00, 0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0xAD, 0x8B, 0x20, 0x02, 0xA1,
            0xC8, 0xDA, 0x12, 0x81, 0x80, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6,
        };
        return send(init, sizeof init);
    }

    bool send(const uint8_t* data, size_t size) { return i2c_master_transmit(device_, data, size, kTimeoutMs) == ESP_OK; }

    i2c_master_bus_handle_t bus_ = nullptr;
    i2c_master_dev_handle_t device_ = nullptr;
    int columnOffset_ = 0;
};

const char* title(const Status& s) {
    switch (s.state) {
    case State::Unconfigured: return "Einrichten";
    case State::Standby: return "Standby";
    case State::Heating: return "Heizt auf";
    case State::Soaking: return "Wärmt durch";
    case State::Ready: return "Bereit";
    case State::Brewing: return s.phase == BrewPhase::Extraction ? "Bezug" : "Präinfusion";
    case State::Flushing: return "Spülen";
    case State::Steam: return s.ready ? "Dampf bereit" : "Dampf";
    case State::Cooldown: return "Kühlt ab";
    case State::Backflush: return "Rückspülen";
    case State::Autotune: return "Autotune";
    case State::Fault: break;
    }
    switch (s.fault) {
    case Fault::Sensor: return "Sensorfehler";
    case Fault::OverTemp: return "Zu heiß";
    case Fault::NoHeat: return "Heizt nicht";
    case Fault::HeaterStuck: return "Stecker ziehen!";
    default: return "Heizung gesperrt";
    }
}

void draw(Canvas& canvas, const Status& s) {
    char line[40];
    char temp[16] = "--.-";   // ohne gueltigen Messwert ist tempC NaN
    if (std::isfinite(s.tempC)) std::snprintf(temp, sizeof temp, "%.1f", static_cast<double>(s.tempC));
    canvas.clear();
    canvas.centered(0, title(s));

    const bool shot = s.state == State::Brewing || s.state == State::Flushing;
    if (shot) std::snprintf(line, sizeof line, "%.1fs", static_cast<double>(s.shotS));
    else std::snprintf(line, sizeof line, "%s°", s.fault == Fault::Sensor ? "--.-" : temp);
    canvas.centered(16, line, 4);

    if (shot && s.scaleConnected) {
        std::snprintf(line, sizeof line, "%s°C  %.1f g", temp, static_cast<double>(s.shotG));
    } else if (shot) {
        std::snprintf(line, sizeof line, "%s°C", temp);
    } else if (s.state == State::Backflush) {
        std::snprintf(line, sizeof line, s.backflushCycle ? "Zyklus %d" : "Schalter ein", s.backflushCycle);
    } else if (s.state == State::Autotune) {
        std::snprintf(line, sizeof line, "Zyklus %d von %d", s.tuneCycle, s.tuneCycles);
    } else if (s.fault == Fault::HeaterStuck) {
        std::snprintf(line, sizeof line, "Heizrelais defekt");
    } else if (const wifi::Info net = wifi::info(); !s.on && !net.ip.empty()) {
        std::snprintf(line, sizeof line, "%s", net.accessPoint ? "WLAN Silvia-Setup" : net.ip.c_str());
    } else {
        std::snprintf(line, sizeof line, "Soll %.1f°C", static_cast<double>(s.state == State::Steam ? s.setC : s.brewSetC));
    }
    canvas.centered(56, line);
}

void displayTask(void* arg) {
    static Canvas canvas;
    Panel panel;
    if (!panel.open(static_cast<DisplayType>(reinterpret_cast<uintptr_t>(arg)))) vTaskDelete(nullptr);

    int errors = 0;
    bool lit = false;
    uint32_t awakeAt = 0;
    while (errors < kMaxErrors) {
        const Status status = control::status();
        const auto now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
        if (status.state != State::Standby) awakeAt = now;
        const bool wanted = now - awakeAt < kDimAfterMs;
        bool ok = true;
        if (wanted) {
            draw(canvas, status);
            ok = panel.show(canvas);
        }
        if (ok && wanted != lit) {
            ok = panel.power(wanted);
            lit = wanted;
        }
        errors = ok ? 0 : errors + 1;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    ESP_LOGW(kTag, "Display antwortet nicht mehr und wird abgeschaltet");
    panel.close();
    vTaskDelete(nullptr);
}

} // namespace

void begin(DisplayType type) {
    const auto arg = reinterpret_cast<void*>(static_cast<uintptr_t>(type));
    xTaskCreatePinnedToCore(displayTask, "display", 4096, arg, board::kPrioDisplay, nullptr, board::kNetCore);
}

} // namespace silvia::display
