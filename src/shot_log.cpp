#include "shot_log.h"

#include "store.h"

#include "freertos/FreeRTOS.h"

#include <algorithm>
#include <ctime>

namespace silvia::shot_log {

namespace {

constexpr time_t kClockIsSet = 1'700'000'000;

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
Log s_log;

} // namespace

void restore(const Log& log) {
    taskENTER_CRITICAL(&s_lock);
    s_log = log;
    taskEXIT_CRITICAL(&s_lock);
}

void add(Shot shot) {
    const time_t now = std::time(nullptr);
    shot.unixTime = now > kClockIsSet ? static_cast<int64_t>(now) : 0;
    taskENTER_CRITICAL(&s_lock);
    shot.seq = ++s_log.lastSeq;
    std::move_backward(s_log.shots.begin(), s_log.shots.end() - 1, s_log.shots.end());
    s_log.shots.front() = shot;
    s_log.count = std::min<uint32_t>(s_log.count + 1, kMaxShots);
    taskEXIT_CRITICAL(&s_lock);
    store::shotsChanged();
}

void clear() {
    taskENTER_CRITICAL(&s_lock);
    s_log.count = 0;
    taskEXIT_CRITICAL(&s_lock);
    store::shotsChanged();
}

bool remove(uint32_t seq) {
    taskENTER_CRITICAL(&s_lock);
    const bool found = erase(s_log, seq);
    taskEXIT_CRITICAL(&s_lock);
    if (found) store::shotsChanged();
    return found;
}

bool setGrind(uint32_t seq, float grind) {
    bool found = false;
    taskENTER_CRITICAL(&s_lock);
    for (uint32_t i = 0; i < s_log.count && !found; ++i) {
        if (s_log.shots[i].seq != seq) continue;
        s_log.shots[i].grind = grind;
        found = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (found) store::shotsChanged();
    return found;
}

uint32_t lastSeq() {
    taskENTER_CRITICAL(&s_lock);
    const uint32_t seq = s_log.lastSeq;
    taskEXIT_CRITICAL(&s_lock);
    return seq;
}

void copy(Log& out) {
    taskENTER_CRITICAL(&s_lock);
    out = s_log;
    taskEXIT_CRITICAL(&s_lock);
}

} // namespace silvia::shot_log
