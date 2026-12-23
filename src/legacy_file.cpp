#include "legacy_file.h"

#include "esp_littlefs.h"
#include "esp_log.h"

#include <cstdio>

namespace silvia::legacy_file {

namespace {
constexpr char kTag[] = "legacy";
constexpr char kPartition[] = "spiffs";
constexpr long kMaxSize = 16 * 1024;
} // namespace

std::string read() {
    esp_vfs_littlefs_conf_t mount{};
    mount.base_path = "/old";
    mount.partition_label = kPartition;
    mount.format_if_mount_failed = false;
    mount.read_only = true;
    if (const esp_err_t err = esp_vfs_littlefs_register(&mount); err != ESP_OK) {
        ESP_LOGW(kTag, "Altes Dateisystem nicht lesbar: %s", esp_err_to_name(err));
        return {};
    }
    std::string text;
    if (std::FILE* file = std::fopen("/old/config.json", "rb")) {
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        std::rewind(file);
        if (size > 0 && size <= kMaxSize) {
            text.resize(static_cast<size_t>(size));
            if (std::fread(text.data(), 1, text.size(), file) != text.size()) text.clear();
        }
        std::fclose(file);
    }
    esp_vfs_littlefs_unregister(kPartition);
    ESP_LOGI(kTag, "Alte config.json: %u Bytes", static_cast<unsigned>(text.size()));
    return text;
}

} // namespace silvia::legacy_file
