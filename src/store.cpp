#include "store.h"

#include "auth.h"
#include "board.h"
#include "control.h"
#include "legacy_file.h"
#include "logic/config_json.h"
#include "logic/legacy_import.h"
#include "shot_log.h"

#include "cJSON.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>

namespace silvia::store {

namespace {

constexpr char kTag[] = "store";
constexpr char kNamespace[] = "silvia";
constexpr const char* kConfigSlots[] = {"cfg_a", "cfg_b"};
constexpr char kShots[] = "shots2";
constexpr char kShotsV1[] = "shots";     // bleibt liegen, damit eine aeltere Firmware ihre Liste noch findet
constexpr char kNotes[] = "notes";
constexpr char kWarmth[] = "warmth";
constexpr uint16_t kConfigVersion = 1;
constexpr uint16_t kShotsVersion = 2;
constexpr uint32_t kMagic = 0x53494C56;

constexpr TickType_t kQuiet = pdMS_TO_TICKS(2000);
constexpr TickType_t kLongest = pdMS_TO_TICKS(10000);
constexpr TickType_t kWarmthPeriod = pdMS_TO_TICKS(60000);
constexpr TickType_t kRetryMax = pdMS_TO_TICKS(300000);

constexpr uint32_t kConfigBit = 1;
constexpr uint32_t kShotsBit = 2;

struct Header {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t sequence;
    uint32_t crc;   // ueber Nutzdaten, begonnen mit der Sequenznummer
};

nvs_handle_t s_nvs = 0;
TaskHandle_t s_task = nullptr;
SemaphoreHandle_t s_writing = nullptr;
std::atomic<bool> s_healthy{true};

uint32_t s_sequence = 0;
int s_nextSlot = 0;
std::string s_lastConfig;

uint32_t checksum(uint32_t sequence, const void* data, size_t size) {
    return esp_rom_crc32_le(sequence, static_cast<const uint8_t*>(data), size);
}

bool writeRecord(const char* key, uint16_t version, uint32_t sequence, const void* data, size_t size) {
    if (!s_nvs || size > UINT16_MAX) return false;
    std::string record(sizeof(Header) + size, '\0');
    const Header header{kMagic, version, static_cast<uint16_t>(size), sequence, checksum(sequence, data, size)};
    std::memcpy(record.data(), &header, sizeof header);
    std::memcpy(record.data() + sizeof header, data, size);
    esp_err_t err = nvs_set_blob(s_nvs, key, record.data(), record.size());
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) ESP_LOGE(kTag, "%s nicht gespeichert: %s", key, esp_err_to_name(err));
    return err == ESP_OK;
}

/// Leer, wenn der Datensatz fehlt oder beschaedigt ist.
std::string readRecord(const char* key, uint16_t version, uint32_t* sequence = nullptr) {
    size_t size = 0;
    if (!s_nvs || nvs_get_blob(s_nvs, key, nullptr, &size) != ESP_OK || size <= sizeof(Header)) return {};
    std::string record(size, '\0');
    if (nvs_get_blob(s_nvs, key, record.data(), &size) != ESP_OK) return {};
    Header header;
    std::memcpy(&header, record.data(), sizeof header);
    record.erase(0, sizeof header);
    if (header.magic != kMagic || header.version != version || header.size != record.size() ||
        header.crc != checksum(header.sequence, record.data(), record.size())) {
        ESP_LOGW(kTag, "Datensatz %s ist beschaedigt", key);
        return {};
    }
    if (sequence) *sequence = header.sequence;
    return record;
}

bool loadConfig(AppConfig& config) {
    bool found = false;
    for (int slot = 0; slot < 2; ++slot) {
        uint32_t sequence = 0;
        std::string text = readRecord(kConfigSlots[slot], kConfigVersion, &sequence);
        AppConfig candidate;
        if (text.empty() || (found && sequence <= s_sequence) || !parseStored(text.data(), text.size(), candidate)) continue;
        config = candidate;
        s_sequence = sequence;
        s_nextSlot = 1 - slot;
        s_lastConfig = std::move(text);
        found = true;
    }
    return found;
}

/// true, wenn die alte Bezugsliste noch da war und jetzt weg ist.
bool dropOldShots() {
    return s_nvs && nvs_erase_key(s_nvs, kShotsV1) == ESP_OK && nvs_commit(s_nvs) == ESP_OK;
}

bool saveConfig(const AppConfig& config) {
    std::string text = storedJson(config);
    if (text == s_lastConfig) return true;
    if (!writeRecord(kConfigSlots[s_nextSlot], kConfigVersion, s_sequence + 1, text.data(), text.size())) {
        s_lastConfig.clear();   // der Slot kann trotzdem neu beschrieben sein: beim naechsten Mal wirklich schreiben
        return false;
    }
    ++s_sequence;
    s_nextSlot = 1 - s_nextSlot;
    s_lastConfig = std::move(text);
    return true;
}

/// Kompakte Form eines Bezugs, das NVS hat nur 20 kB. Messwerte in Zehnteln.
struct StoredShot {
    uint32_t seq;
    uint32_t unixTime;
    uint16_t seconds, startC, minC, setC, grams;
    char bean[34];
    // Ab hier seit Version 2.
    uint16_t extractS, doseG, targetG, goalS;
    uint16_t centiGrind;
    uint16_t reserved;
};
static_assert(sizeof(StoredShot) == 64);
constexpr size_t kShotSizeV1 = 52;

uint16_t deci(float value) {
    return static_cast<uint16_t>(std::lround(std::clamp(value, 0.0f, 6000.0f) * 10));
}

/// Datensatz: letzte laufende Nummer, danach die Bezuege.
bool saveShots() {
    const auto log = std::make_unique<shot_log::Log>();
    shot_log::copy(*log);
    std::string raw(reinterpret_cast<const char*>(&log->lastSeq), sizeof log->lastSeq);
    for (uint32_t i = 0; i < log->count; ++i) {
        const Shot& s = log->shots[i];
        StoredShot out{s.seq, static_cast<uint32_t>(s.unixTime), deci(s.seconds), deci(s.startC), deci(s.minC), deci(s.setC), deci(s.grams), "",
                       deci(s.extractS), deci(s.doseG), deci(s.targetG), deci(s.goalS), static_cast<uint16_t>(std::lround(std::clamp(s.grind, 0.0f, kMaxGrind) * 100)), 0};
        std::memcpy(out.bean, s.bean, sizeof s.bean);
        raw.append(reinterpret_cast<const char*>(&out), sizeof out);
    }
    if (!writeRecord(kShots, kShotsVersion, 0, raw.data(), raw.size())) return false;
    // Liste geloescht: auch die alte Fassung entfernen.
    if (log->count == 0) dropOldShots();
    return true;
}

void loadShots() {
    std::string raw = readRecord(kShots, kShotsVersion);
    size_t size = sizeof(StoredShot);
    if (raw.empty()) {
        raw = readRecord(kShotsV1, 1);
        size = kShotSizeV1;
    }
    const auto log = std::make_unique<shot_log::Log>();
    if (raw.size() < sizeof log->lastSeq) return;
    std::memcpy(&log->lastSeq, raw.data(), sizeof log->lastSeq);
    for (size_t at = sizeof log->lastSeq; at + size <= raw.size() && log->count < shot_log::kMaxShots; at += size) {
        StoredShot in{};
        std::memcpy(&in, raw.data() + at, size);
        Shot& s = log->shots[log->count++];
        s.seq = in.seq;
        s.unixTime = in.unixTime;
        s.seconds = in.seconds / 10.0f;
        s.startC = in.startC / 10.0f;
        s.minC = in.minC / 10.0f;
        s.setC = in.setC / 10.0f;
        s.grams = in.grams / 10.0f;
        s.extractS = size == kShotSizeV1 ? s.seconds : in.extractS / 10.0f;   // Version 1 trennte die Praeinfusion nicht
        s.doseG = in.doseG / 10.0f;
        s.targetG = in.targetG / 10.0f;
        s.goalS = in.goalS / 10.0f;
        s.grind = in.centiGrind / 100.0f;
        std::memcpy(s.bean, in.bean, sizeof s.bean - 1);
    }
    shot_log::restore(*log);
}

/// Boiler und Gruppe in Zehntelgrad in einem einzigen NVS-Eintrag: klein, unteilbar, wenig Verschleiss.
Warmth loadWarmth() {
    uint32_t packed = 0;
    if (!s_nvs || nvs_get_u32(s_nvs, kWarmth, &packed) != ESP_OK) return {};
    return {static_cast<float>(packed >> 16) / 10, static_cast<float>(packed & 0xffff) / 10};
}

/// Nur bei einer spuerbaren Aenderung; im Dauerbetrieb wird deshalb nichts geschrieben.
void saveWarmth() {
    constexpr float kChangeK = 0.5f;
    static Warmth last;
    const Warmth now = control::status().warmth;
    if (!s_nvs || !std::isfinite(now.boilerC) || !std::isfinite(now.groupC)) return;
    if (std::fabs(now.boilerC - last.boilerC) < kChangeK && std::fabs(now.groupC - last.groupC) < kChangeK) return;
    const uint32_t packed = static_cast<uint32_t>(deci(now.boilerC)) << 16 | deci(now.groupC);
    if (nvs_set_u32(s_nvs, kWarmth, packed) == ESP_OK && nvs_commit(s_nvs) == ESP_OK) last = now;
}

std::string joinNotes(const std::vector<std::string>& notes) {
    std::string text;
    for (const std::string& note : notes) text += note + '\n';
    return text;
}

std::vector<std::string> splitNotes(const std::string& text) {
    std::vector<std::string> notes;
    for (size_t from = 0, to; (to = text.find('\n', from)) != std::string::npos; from = to + 1) {
        notes.push_back(text.substr(from, to - from));
    }
    return notes;
}

void openNvs(std::vector<std::string>& notes) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // In diesen beiden Faellen ist die Partition nicht mehr lesbar; alles andere bleibt unangetastet.
        ESP_LOGE(kTag, "NVS unlesbar (%s), wird neu angelegt", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
        notes.emplace_back("Der interne Speicher war beschädigt und wurde neu angelegt. Bitte WLAN und Einstellungen prüfen.");
    }
    if (err == ESP_OK) err = nvs_open(kNamespace, NVS_READWRITE, &s_nvs);
    if (err != ESP_OK) {
        s_nvs = 0;
        s_healthy = false;
        ESP_LOGE(kTag, "NVS nicht verfuegbar: %s", esp_err_to_name(err));
    }
}

void importOldFirmware(Boot& boot) {
    const std::string text = legacy_file::read();
    LegacyImport import;
    // Ohne Fund wird nichts gespeichert: Bis der Nutzer selbst etwas einstellt, versucht es der naechste Start erneut.
    if (text.empty()) {
        boot.notes.emplace_back("Keine Einstellungen der alten Firmware gefunden. Bitte Hardware und PID-Werte in den Einstellungen prüfen und bestätigen, vorher heizt die Maschine nicht.");
        return;
    }
    if (!importLegacy(text.data(), text.size(), import)) {
        boot.notes.emplace_back("Die Einstellungen der alten Firmware sind beschädigt und wurden nicht übernommen. Bitte Hardware und PID-Werte prüfen und bestätigen, vorher heizt die Maschine nicht.");
        return;
    }
    if (import.config.auth.enabled) auth::setPassword(import.config.auth, import.authPassword);
    boot.config = import.config;
    boot.notes.emplace_back("Einstellungen der alten Firmware übernommen. Bitte einmal prüfen.");
    boot.notes.insert(boot.notes.end(), import.notes.begin(), import.notes.end());
    s_healthy = saveConfig(boot.config);
    const std::string joined = joinNotes(boot.notes);
    writeRecord(kNotes, 1, 0, joined.data(), joined.size());
}

bool writePending(uint32_t bits) {
    xSemaphoreTake(s_writing, portMAX_DELAY);
    const auto save = [bits] {
        bool ok = true;
        if (bits & kConfigBit) ok &= saveConfig(control::config());
        if (bits & kShotsBit) ok &= saveShots();
        return ok;
    };
    bool ok = save();
    // Mit vielen Bohnen wird das NVS eng. Die alte Liste ist entbehrlich und macht Platz.
    if (!ok && dropOldShots()) ok = save();
    s_healthy = ok;
    xSemaphoreGive(s_writing);
    return ok;
}

void storeTask(void*) {
    TickType_t retry = kQuiet;
    uint32_t pending = 0;
    TickType_t warmthAt = xTaskGetTickCount();
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pending ? retry : kWarmthPeriod);
        if (xTaskGetTickCount() - warmthAt >= kWarmthPeriod) {
            warmthAt = xTaskGetTickCount();
            xSemaphoreTake(s_writing, portMAX_DELAY);
            saveWarmth();
            xSemaphoreGive(s_writing);
        }
        pending |= bits;
        // Ruhe abwarten, aber hoechstens zehn Sekunden.
        const TickType_t first = xTaskGetTickCount();
        while (bits && xTaskGetTickCount() - first < kLongest && xTaskNotifyWait(0, UINT32_MAX, &bits, kQuiet) == pdTRUE) {
            pending |= bits;
        }
        if (pending == 0) continue;
        if (writePending(pending)) {
            pending = 0;
            retry = kQuiet;
        } else {
            retry = std::min(retry * 2, kRetryMax);
        }
    }
}

void notify(uint32_t bit) {
    if (s_task) xTaskNotify(s_task, bit, eSetBits);
}

} // namespace

Boot load() {
    s_writing = xSemaphoreCreateMutex();
    Boot boot;
    openNvs(boot.notes);
    if (loadConfig(boot.config)) {
        for (std::string& note : splitNotes(readRecord(kNotes, 1))) boot.notes.push_back(std::move(note));
    } else {
        importOldFirmware(boot);
    }
    loadShots();
    boot.warmth = loadWarmth();
    return boot;
}

void begin() {
    xTaskCreatePinnedToCore(storeTask, "store", 5120, nullptr, board::kPrioStore, &s_task, board::kNetCore);
}

void configChanged() {
    notify(kConfigBit);
}

void shotsChanged() {
    notify(kShotsBit);
}

void flush() {
    writePending(kConfigBit | kShotsBit);
    xSemaphoreTake(s_writing, portMAX_DELAY);
    saveWarmth();
    xSemaphoreGive(s_writing);
}

bool flushConfig() {
    return writePending(kConfigBit);
}

bool healthy() {
    return s_healthy;
}

} // namespace silvia::store
