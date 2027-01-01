// Die letzten 30 Bezuege, im RAM gehalten und von der Speichertask gesichert.
#pragma once

#include "core/types.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace silvia::shot_log {

constexpr size_t kMaxShots = 30;

struct Log {
    uint32_t lastSeq = 0;
    uint32_t count = 0;
    std::array<Shot, kMaxShots> shots{};   // neuester zuerst
};

/// Nimmt einen Bezug heraus, `lastSeq` zaehlt weiter; false, wenn es ihn nicht gibt.
inline bool erase(Log& log, uint32_t seq) {
    const auto end = log.shots.begin() + log.count;
    const auto at = std::find_if(log.shots.begin(), end, [seq](const Shot& s) { return s.seq == seq; });
    if (at == end) return false;
    std::move(at + 1, end, at);
    --log.count;
    return true;
}

void restore(const Log& log);
/// Aus der Regeltask: vergibt die laufende Nummer und die Uhrzeit.
void add(Shot shot);
void clear();
/// Aus der Regeltask: loescht einen Bezug; false, wenn es ihn nicht mehr gibt.
bool remove(uint32_t seq);
/// Berichtigt den Mahlgrad eines Bezugs; false, wenn es ihn nicht mehr gibt.
bool setGrind(uint32_t seq, float grind);
uint32_t lastSeq();
void copy(Log& out);

} // namespace silvia::shot_log
