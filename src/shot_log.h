// Die letzten 30 Bezuege, im RAM gehalten und von der Speichertask gesichert.
#pragma once

#include "core/types.h"

#include <array>
#include <cstddef>

namespace silvia::shot_log {

constexpr size_t kMaxShots = 30;

struct Log {
    uint32_t lastSeq = 0;
    uint32_t count = 0;
    std::array<Shot, kMaxShots> shots{};   // neuester zuerst
};

void restore(const Log& log);
/// Aus der Regeltask: vergibt die laufende Nummer und die Uhrzeit.
void add(Shot shot);
void clear();
/// Berichtigt den Mahlgrad eines Bezugs; false, wenn es ihn nicht mehr gibt.
bool setGrind(uint32_t seq, float grind);
uint32_t lastSeq();
void copy(Log& out);

} // namespace silvia::shot_log
