// Gerade genug ESP-IDF und FreeRTOS, um control.cpp auf dem PC in einem einzigen Thread laufen zu lassen.
// run.py legt fuer jeden eingebundenen IDF-Header eine Datei an, die hierher zeigt.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

using esp_err_t = int;
using BaseType_t = int;
using TickType_t = uint32_t;
constexpr esp_err_t ESP_OK = 0, ESP_ERR_NO_MEM = 0x101;
constexpr BaseType_t pdTRUE = 1, pdFALSE = 0, pdPASS = 1, pdFAIL = 0;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_ERROR_CHECK(x) static_cast<void>(x)

enum gpio_num_t { GPIO_NUM_2 = 2, GPIO_NUM_16 = 16, GPIO_NUM_17, GPIO_NUM_21 = 21, GPIO_NUM_22, GPIO_NUM_27 = 27, GPIO_NUM_34 = 34, GPIO_NUM_35, GPIO_NUM_39 = 39 };

struct portMUX_TYPE {};
#define portMUX_INITIALIZER_UNLOCKED {}
inline void taskENTER_CRITICAL(portMUX_TYPE*) {}
inline void taskEXIT_CRITICAL(portMUX_TYPE*) {}

namespace fake {
struct CycleDone {};
inline uint32_t ms = 1000;
inline void (*task)(void*) = nullptr;
/// Antwortverhalten der Regeltask bei den naechsten Auftraegen: 'k' = rechtzeitig, 'l' = zu spaet, 's' = gar nicht.
inline std::deque<char> replies;

/// Ein Durchlauf der Regeltask; sie endet an ihrem Warteaufruf.
inline void cycle() {
    try {
        task(nullptr);
    } catch (const CycleDone&) {
    }
}
} // namespace fake

inline int64_t esp_timer_get_time() { return fake::ms * int64_t{1000}; }
inline uint32_t esp_random() { return 4711; }
inline esp_err_t esp_task_wdt_add(void*) { return ESP_OK; }
inline esp_err_t esp_task_wdt_reset() { return ESP_OK; }
inline TickType_t xTaskGetTickCount() { return fake::ms; }
inline BaseType_t xTaskDelayUntil(TickType_t*, TickType_t ticks) {
    fake::ms += ticks;
    throw fake::CycleDone{};
}
inline BaseType_t xTaskCreatePinnedToCore(void (*task)(void*), const char*, int, void*, int, void*, int) {
    fake::task = task;
    return pdPASS;
}

struct FakeQueue {
    size_t item;
    std::deque<std::vector<uint8_t>> items;
};
using QueueHandle_t = FakeQueue*;
using SemaphoreHandle_t = int*;
inline QueueHandle_t xQueueCreate(int, size_t item) { return new FakeQueue{item, {}}; }
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new int; }
inline void xSemaphoreTake(SemaphoreHandle_t, TickType_t) {}
inline void xSemaphoreGive(SemaphoreHandle_t) {}
inline void xQueueReset(QueueHandle_t q) { q->items.clear(); }
inline BaseType_t xQueueSend(QueueHandle_t q, const void* data, TickType_t) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    q->items.emplace_back(bytes, bytes + q->item);
    return pdTRUE;
}
inline void xQueueOverwrite(QueueHandle_t q, const void* data) {
    q->items.clear();
    xQueueSend(q, data, 0);
}
/// Wer hier warten will, laesst die Regeltask laufen.
inline BaseType_t xQueueReceive(QueueHandle_t q, void* out, TickType_t wait) {
    if (wait > 0) {
        const char mode = fake::replies.empty() ? 'k' : fake::replies.front();
        if (!fake::replies.empty()) fake::replies.pop_front();
        if (mode != 's') fake::cycle();
        if (mode != 'k') return pdFALSE;
    }
    if (q->items.empty()) return pdFALSE;
    std::memcpy(out, q->items.front().data(), q->item);
    q->items.pop_front();
    return pdTRUE;
}
