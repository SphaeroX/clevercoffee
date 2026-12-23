#include "ota.h"

#include "control.h"
#include "system.h"

#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <cstring>

namespace silvia::ota {

namespace {

constexpr char kTag[] = "ota";
constexpr int64_t kConfirmAfterUs = 60'000'000;
constexpr int64_t kGiveUpAfterUs = 180'000'000;
constexpr size_t kDescOffset = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t);
static_assert(kDescOffset + sizeof(esp_app_desc_t) == kHeadSize);

bool unconfirmed() {
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}

} // namespace

Update::~Update() {
    if (handle_) esp_ota_abort(handle_);
}

const char* Update::begin(size_t size) {
    slot_ = esp_ota_get_next_update_partition(nullptr);
    if (!slot_) return "Kein freier Speicherplatz für das Update";
    if (size < kHeadSize) return "Die Datei ist keine Firmware";
    if (size > slot_->size) return "Die Datei ist zu groß";
    if (const esp_err_t err = esp_ota_begin(slot_, OTA_WITH_SEQUENTIAL_WRITES, &handle_); err != ESP_OK) {
        handle_ = 0;
        if (err == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) return "Das letzte Update wird noch geprüft, bitte eine Minute warten";
        return "Das Update konnte nicht gestartet werden";
    }
    return nullptr;
}

const char* Update::write(const uint8_t* data, size_t size) {
    if (written_ == 0) {
        esp_image_header_t image;
        esp_app_desc_t desc;
        std::memcpy(&image, data, sizeof image);
        std::memcpy(&desc, data + kDescOffset, sizeof desc);
        const esp_app_desc_t* own = esp_app_get_description();
        if (image.magic != ESP_IMAGE_HEADER_MAGIC || desc.magic_word != ESP_APP_DESC_MAGIC_WORD) return "Die Datei ist keine Firmware";
        if (image.chip_id != ESP_CHIP_ID_ESP32 || std::strncmp(desc.project_name, own->project_name, sizeof desc.project_name) != 0) {
            return "Die Firmware ist nicht für diese Maschine";
        }
    }
    if (esp_ota_write(handle_, data, size) != ESP_OK) return "Schreiben in den Flash fehlgeschlagen";
    written_ += size;
    return nullptr;
}

const char* Update::finish() {
    const esp_err_t err = esp_ota_end(handle_);
    handle_ = 0;
    if (err != ESP_OK) return "Die Firmware ist beschädigt";
    if (esp_ota_set_boot_partition(slot_) != ESP_OK) return "Umschalten auf die neue Firmware fehlgeschlagen";
    return nullptr;
}

void confirm() {
    if (unconfirmed() && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) ESP_LOGI(kTag, "Neue Firmware bestaetigt");
}

void selfTest(bool healthy) {
    static bool done = false;
    if (done) return;
    if (!unconfirmed()) {
        done = true;
        return;
    }
    const int64_t uptime = esp_timer_get_time();
    if (healthy && uptime > kConfirmAfterUs) {
        confirm();
        done = true;
    } else if (uptime > kGiveUpAfterUs && esp_ota_check_rollback_is_possible() && control::suspend(false) == control::Result::Ok) {
        ESP_LOGE(kTag, "Selbsttest fehlgeschlagen, zurueck zur vorherigen Firmware");
        if (esp_ota_mark_app_invalid_rollback() == ESP_OK) system::restartSoon();
        done = true;
    }
}

} // namespace silvia::ota
