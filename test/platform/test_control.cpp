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
namespace {
shot_log::Log s_log;
}
void shot_log::add(Shot shot) {
    for (size_t i = s_log.shots.size() - 1; i > 0; --i) s_log.shots[i] = s_log.shots[i - 1];
    s_log.shots[0] = shot;
    ++s_log.count;
}
bool shot_log::remove(uint32_t seq) { return erase(s_log, seq); }
void shot_log::copy(Log& out) { out = s_log; }
bool shot_log::setGrind(uint32_t seq, float grind) {
    for (uint32_t i = 0; i < s_log.count; ++i) {
        if (s_log.shots[i].seq == seq) return s_log.shots[i].grind = grind, true;
    }
    return false;
}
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

Shot pastShot(uint32_t seq, float seconds, float grind) {
    Shot s;
    s.seq = seq;
    s.seconds = s.extractS = seconds;
    s.grams = s.targetG = 36;
    s.doseG = 18;
    s.goalS = 28;
    s.grind = grind;
    std::strcpy(s.bean, control::config().machine.beans[0].name);
    return s;
}

void setBean(float grind) {
    uint32_t revision = 0;
    AppConfig next = control::config(&revision);
    next.machine.beans[0].grind = grind;
    CHECK(control::applyConfig(next, revision) == Result::Ok);
}

void testCorrectGrind() {
    s_log = {};
    s_log.count = 2;
    s_log.shots[0] = pastShot(8, 28, 12);   // Muehle war schon auf 9, eingetragen war noch 12
    s_log.shots[1] = pastShot(7, 22, 12);
    setBean(12);
    CHECK(control::correctGrind(99, 9) == Result::Rejected);
    CHECK(control::config().machine.grinder.trust == 0);

    // Ohne den Stand davor (nach einem Neustart) wird nur berichtigt, nicht noch einmal gelernt.
    CHECK(control::correctGrind(8, 9) == Result::Ok);
    CHECK(s_log.shots[0].grind == 9 && control::config().machine.beans[0].grind == 9);
    CHECK(control::config().machine.grinder.trust == 0);

    // War gar nichts eingetragen, zaehlt der Bezug jetzt zum ersten Mal.
    s_log.shots[0].grind = 0;
    setBean(0);
    CHECK(control::correctGrind(8, 9) == Result::Ok);
    const Grinder learned = control::config().machine.grinder;
    CHECK(learned.trust > 0 && learned.slope > 0.05f && learned.slope < 0.11f && control::config().machine.beans[0].grind == 9);

    // Hin und zurueck berichtigt: derselbe Stand, nichts doppelt gezaehlt.
    CHECK(control::correctGrind(8, 10) == Result::Ok);
    CHECK(control::config().machine.grinder.slope != learned.slope);
    CHECK(control::correctGrind(8, 9) == Result::Ok);
    CHECK(control::config().machine.grinder.slope == learned.slope && control::config().machine.grinder.trust == learned.trust);

    // Nummerierung neu begonnen: die Grenze der alten Muehle faellt weg.
    uint32_t revision = 0;
    AppConfig next = control::config(&revision);
    next.machine.grinder.since = 100;
    CHECK(control::applyConfig(next, revision) == Result::Ok);
    s_log.shots[0].grind = 0;
    CHECK(control::correctGrind(8, 9) == Result::Ok && control::config().machine.grinder.since == 0);

    // Die Bohne ist inzwischen weitergestellt oder der Bezug ist aelter: ihr Wert bleibt.
    setBean(8);
    CHECK(control::correctGrind(8, 10) == Result::Ok && control::config().machine.beans[0].grind == 8);
    setBean(12);
    CHECK(control::correctGrind(7, 13) == Result::Ok && control::config().machine.beans[0].grind == 12);
}

void setGrinder(const Grinder& grinder) {
    uint32_t revision = 0;
    AppConfig next = control::config(&revision);
    next.machine.grinder = grinder;
    CHECK(control::applyConfig(next, revision) == Result::Ok);
}

void testDeleteShot() {
    setGrinder({});
    setBean(0);
    s_log = {};
    s_log.lastSeq = 9;
    s_log.count = 3;
    s_log.shots[0] = pastShot(9, 28, 0);
    s_log.shots[1] = pastShot(8, 22, 12);
    s_log.shots[2] = pastShot(7, 22, 12);
    CHECK(control::correctGrind(9, 9) == Result::Ok && control::config().machine.grinder.trust > 0);
    const Grinder learned = control::config().machine.grinder;

    // Ein aelterer Bezug: Reihenfolge und Gelerntes bleiben.
    CHECK(control::deleteShot(99) == Result::Rejected && s_log.count == 3);
    CHECK(control::deleteShot(8) == Result::Ok);
    CHECK(s_log.count == 2 && s_log.shots[0].seq == 9 && s_log.shots[1].seq == 7 && s_log.lastSeq == 9);
    CHECK(control::deleteShot(8) == Result::Rejected);
    CHECK(control::config().machine.grinder.trust == learned.trust);

    // Der neueste: das daraus Gelernte geht mit, der naechste wird nicht doppelt gelernt.
    CHECK(control::deleteShot(9) == Result::Ok && s_log.count == 1 && s_log.shots[0].seq == 7);
    CHECK(control::config().machine.grinder.trust == 0);
    CHECK(control::correctGrind(7, 11) == Result::Ok && control::config().machine.grinder.trust == 0);
    CHECK(control::deleteShot(7) == Result::Ok && s_log.count == 0 && s_log.lastSeq == 9);
    CHECK(control::deleteShot(7) == Result::Rejected);

    // Muehle nach Bezug 9 gewechselt, dann 9 geloescht: 8 zaehlt weiter zur alten Muehle.
    s_log.count = 2;
    s_log.shots[0] = pastShot(9, 28, 9);
    s_log.shots[1] = pastShot(8, 22, 12);
    Grinder changed;
    changed.since = 9;
    setGrinder(changed);
    CHECK(control::deleteShot(9) == Result::Ok && control::config().machine.grinder.since == 8);

    // Volle Liste, aeltester und mittlerer Eintrag.
    s_log.count = shot_log::kMaxShots;
    for (uint32_t i = 0; i < s_log.count; ++i) s_log.shots[i] = pastShot(40 - i, 28, 9);
    CHECK(control::deleteShot(11) == Result::Ok && control::deleteShot(25) == Result::Ok);
    CHECK(s_log.count == 28 && s_log.shots[14].seq == 26 && s_log.shots[15].seq == 24 && s_log.shots[27].seq == 12);
}

} // namespace

int main() {
    AppConfig config;
    config.machine.hw.confirmed = true;
    control::begin(config, false, Warmth{85, 83});
    for (int i = 0; i < 10; ++i) fake::cycle();   // Schalterstellungen gelten erst nach fuenf Schritten
    CHECK(control::status().warmth.groupC > 82.9f && control::status().warmth.groupC < 83.2f);   // gemerkter Stand
    testHardwareChange();
    testCorrectGrind();
    testDeleteShot();
    std::printf("Regeltask: %d Pruefungen, %d Fehler\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
