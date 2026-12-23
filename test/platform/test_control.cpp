// PC-Test der Regeltask: Anhalten der Maschine und unteilbare Aenderung der Verdrahtung.
#include "control.h"
#include "fake_idf.h"
#include "history.h"
#include "logic/config_json.h"
#include "outputs.h"
#include "scale/scale.h"
#include "sensor.h"
#include "shot_log.h"
#include "store.h"
#include "switches.h"

#include <cstdio>

using namespace silvia;

namespace {
int s_failed = 0;
int s_checks = 0;
bool s_locked = false;
bool s_brewSwitch = false;
Outputs s_outputs;

#define CHECK(condition)                                                \
    do {                                                                \
        ++s_checks;                                                     \
        if (!(condition)) {                                             \
            ++s_failed;                                                 \
            std::printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        }                                                               \
    } while (0)
} // namespace

// Attrappen der uebrigen Plattform
void outputs::set(const Outputs& wanted, LampMode) { s_outputs = wanted; }
void outputs::lockOff() { s_locked = true; }
void outputs::unlock() { s_locked = false; }
sensor::Sample sensor::read() { return {.valid = true, .celsius = 85}; }
switches::State switches::take() { return {.brew = s_brewSwitch, .steam = false, .power = false}; }
void shot_log::add(Shot) {}
void store::configChanged() {}
void history::add(std::optional<float>, float, float) {}
void scale::setActive(bool) {}
void scale::setPreferred(const char*) {}
scale::Reading scale::read() { return {}; }
void scale::tare() {}
void scale::startTimer() {}
void scale::stopTimer() {}

namespace {

using control::Result;

/// Aendert Verdrahtung und Dampftemperatur in einem Auftrag.
AppConfig proposal(uint32_t* revision) {
    AppConfig next = control::config(revision);
    next.machine.hw.heaterActiveHigh = false;
    next.machine.steamTempC = 125;
    return next;
}

/// Maschine arbeitet normal: Einschalten wirkt, und die alten Einstellungen gelten.
void checkReleased(const std::string& before) {
    CHECK(!s_locked);
    CHECK(settingsJson(control::config()) == before);
    CHECK(control::command(Command::PowerOn) == Result::Ok);
    fake::cycle();
    CHECK(control::status().on && s_outputs.heaterPct > 0);
}

void testHardwareChange() {
    const std::string before = settingsJson(control::config());
    uint32_t revision = 0;
    checkReleased(before);

    // Im Bezug: abgelehnt, nichts geaendert, der Bezug laeuft weiter.
    s_brewSwitch = true;
    for (int i = 0; i < 5; ++i) fake::cycle();
    CHECK(control::status().state == State::Brewing);
    AppConfig next = proposal(&revision);
    CHECK(control::applyAndHold(next, revision) == Result::Rejected);
    CHECK(!s_locked && s_outputs.pump && settingsJson(control::config()) == before);
    s_brewSwitch = false;
    for (int i = 0; i < 100; ++i) fake::cycle();
    CHECK(control::status().state != State::Brewing);

    // Veralteter Stand: nicht anhalten.
    next = proposal(&revision);
    CHECK(control::applyAndHold(next, revision - 1) == Result::Conflict);
    CHECK(!s_locked);

    // Erfolg: uebernommen und angehalten, bis zum Neustart nimmt die Maschine nichts mehr an.
    CHECK(control::applyAndHold(next, revision) == Result::Ok);
    CHECK(s_locked && s_outputs.heaterPct == 0 && !s_outputs.pump);
    uint32_t after = 0;
    CHECK(!control::config(&after).machine.hw.heaterActiveHigh && after != revision);
    CHECK(control::command(Command::PowerOn) == Result::Rejected && control::suspend(false) == Result::Rejected);
    CHECK(control::applyAndHold(control::config(&revision), revision) == Result::Rejected);

    // Speichern fehlgeschlagen: resume() stellt den alten Stand wieder her.
    control::resume();
    checkReleased(before);

    // Keine rechtzeitige Antwort, ob der Auftrag noch ankam oder nicht; auch resume() darf dabei haengen.
    for (const char* replies : {"s", "l", "ls", "lls"}) {
        next = proposal(&revision);
        fake::replies.assign(replies, replies + std::strlen(replies));
        CHECK(control::applyAndHold(next, revision) == Result::Busy);
        checkReleased(before);
    }
    fake::replies = {'l'};
    CHECK(control::suspend(false) == Result::Busy);
    checkReleased(before);
}

} // namespace

int main() {
    AppConfig config;
    config.machine.hw.confirmed = true;
    control::begin(config, false, Warmth{85, 83});
    for (int i = 0; i < 10; ++i) fake::cycle();   // Schalterstellungen gelten erst nach fuenf Schritten
    CHECK(control::status().warmth.groupC > 82.9f && control::status().warmth.groupC < 83.2f);   // gemerkter Stand
    testHardwareChange();
    std::printf("Regeltask: %d Pruefungen, %d Fehler\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
