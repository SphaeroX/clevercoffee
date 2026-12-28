// PC-Tests fuer Import, Einstellungs-JSON, Namenspruefung, Sensordekoder und Entprellung.
#include "logic/config_json.h"
#include "logic/debouncer.h"
#include "logic/legacy_import.h"
#include "logic/own_host.h"
#include "logic/sensor_codec.h"
#include "logic/json_writer.h"
#include "logic/state_json.h"

#include "cJSON.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace silvia;

namespace {

int s_failed = 0;
int s_checks = 0;

#define CHECK(condition)                                                    \
    do {                                                                    \
        ++s_checks;                                                         \
        if (!(condition)) {                                                 \
            ++s_failed;                                                     \
            std::printf("%s:%d: %s\n", __FILE__, __LINE__, #condition);     \
        }                                                                   \
    } while (0)

bool near(float a, float b) {
    return std::fabs(a - b) < 1e-3f;
}

// --- Import der alten config.json ---

std::string legacyFile(const std::string& extra = "", int heater = 1, int pump = 1, int valve = 1) {
    char relays[256];
    std::snprintf(relays, sizeof relays,
                  R"("relays":{"heater":{"trigger_type":%d},"pump":{"trigger_type":%d},"valve":{"trigger_type":%d}})", heater, pump, valve);
    return std::string(R"({"hardware":{)") + relays +
           R"(,"switches":{"brew":{"enabled":true,"type":1,"mode":0},"steam":{"enabled":true,"type":1,"mode":0},
               "power":{"enabled":false,"type":1,"mode":0}},"sensors":{"temperature":{"type":0}}})" + extra + "}";
}

LegacyImport import(const std::string& text, bool expected = true) {
    LegacyImport out;
    CHECK(importLegacy(text.data(), text.size(), out) == expected);
    return out;
}

bool hasNote(const LegacyImport& i, const char* part) {
    for (const auto& note : i.notes) {
        if (note.find(part) != std::string::npos) return true;
    }
    return false;
}

void testImportHardware() {
    CHECK(import(legacyFile()).config.machine.hw.confirmed);
    const LegacyImport low = import(legacyFile("", 0, 1, 0));
    CHECK(low.config.machine.hw.confirmed);
    CHECK(!low.config.machine.hw.heaterActiveHigh);
    CHECK(low.config.machine.hw.pumpActiveHigh);
    CHECK(!low.config.machine.hw.valveActiveHigh);

    // Fehlende oder falsche Angaben duerfen nie zu einer bestaetigten Verdrahtung fuehren.
    CHECK(!import("{}").config.machine.hw.confirmed);
    CHECK(!import(legacyFile("", 2)).config.machine.hw.confirmed);
    CHECK(!import(legacyFile("", 1, -1)).config.machine.hw.confirmed);
    for (const char* text : {"", "{", "null", "[]", "42", "\"x\"", "{\"hardware\":null}x"}) {
        CHECK(!import(text, false).config.machine.hw.confirmed);
    }
    for (const char* cut : {R"("heater":{"trigger_type":1})", R"("pump":{"trigger_type":1})", R"("valve":{"trigger_type":1})",
                            R"("temperature":{"type":0})", R"("type":1,"mode":0},"steam")"}) {
        for (const char* replacement : {R"("x":0)", R"("x":null)"}) {
            std::string text = legacyFile();
            const size_t at = text.find(cut);
            CHECK(at != std::string::npos);
            const bool isSwitch = std::strstr(cut, "steam") != nullptr;
            text.replace(at, std::strlen(cut), isSwitch ? std::string(replacement) + R"(},"steam")" : replacement);
            CHECK(!import(text).config.machine.hw.confirmed);
        }
    }
    for (const char* value : {"null", "\"1\"", "true", "1.5", "2"}) {
        std::string text = legacyFile();
        const std::string cut = R"("heater":{"trigger_type":1})";
        text.replace(text.find(cut), cut.size(), std::string(R"("heater":{"trigger_type":)") + value + "}");
        CHECK(!import(text).config.machine.hw.confirmed);
    }

    std::string factory = legacyFile();
    factory.replace(factory.find(R"("enabled":true)"), 14, R"("enabled":false)");
    const LegacyImport f = import(factory);
    CHECK(!f.config.machine.hw.confirmed);
    CHECK(f.config.machine.hw.brew.enabled);
    CHECK(hasNote(f, "Werkseinstellungen"));

    // Aeltere Versionen schrieben 0/1 statt true/false; Taster und Oeffner.
    std::string old = legacyFile();
    old.replace(old.find(R"("enabled":true,"type":1,"mode":0)"), 32, R"("enabled":1,"type":0,"mode":1)");
    const HardwareConfig hw = import(old).config.machine.hw;
    CHECK(hw.confirmed && hw.brew.enabled && !hw.brew.toggle && hw.brew.normallyClosed);
}

void testImportControl() {
    const LegacyImport i = import(legacyFile(R"(,"pid":{"enabled":true,"power_on_behaviour":2,"regular":{"kp":62,"tn":52,"tv":11.5,"i_max":55}},
        "brew":{"setpoint":95,"temp_offset":3.5},"steam":{"setpoint":120},"standby":{"enabled":false,"time":40},
        "backflush":{"cycles":7,"fill_time":6,"flush_time":12})"));
    const Settings& s = i.config.machine;
    const Settings measured;   // gemessene Standardwerte, die alten PID-Werte gelten nicht mehr
    CHECK(near(s.pid.kp, measured.pid.kp) && near(s.pid.ti, measured.pid.ti) && near(s.pid.td, measured.pid.td));
    CHECK(hasNote(i, "PID-Werte wurden nicht übernommen"));
    CHECK(near(s.beans[0].tempC, 95) && near(s.sensorOffsetC, 3.5f) && near(s.steamTempC, 120));
    CHECK(!s.standbyEnabled && near(s.standbyMin, 40));
    CHECK(s.backflushCycles == 7 && near(s.backflushFillS, 6) && near(s.backflushFlushS, 12));
    CHECK(s.powerOn == PowerOn::Restore && s.lastOn);

    const LegacyImport missing = import(legacyFile());
    CHECK(missing.config.machine.powerOn == PowerOn::Standby && hasNote(missing, "Standby"));

    const LegacyImport hot = import(legacyFile(R"(,"brew":{"setpoint":110},"steam":{"setpoint":140})"));
    CHECK(near(hot.config.machine.beans[0].tempC, 105) && near(hot.config.machine.steamTempC, 135));
    CHECK(hasNote(hot, "Brühtemperatur") && hasNote(hot, "Dampftemperatur"));

    std::string dallas = legacyFile(R"(,"steam":{"setpoint":130})");
    dallas.replace(dallas.find(R"("temperature":{"type":0})"), 24, R"("temperature":{"type":1})");
    const Settings d = import(dallas).config.machine;
    CHECK(d.hw.sensor == SensorType::Ds18b20 && near(d.steamTempC, 120));

    const Settings wild = import(legacyFile(R"(,"pid":{"regular":{"kp":1e99,"tn":-5,"tv":1e30}},"brew":{"setpoint":-1e9,"temp_offset":1e9})")).config.machine;
    Settings copy = wild;
    CHECK(!sanitize(copy));
}

void testImportBrewing() {
    const char* values = R"("by_time":{"enabled":%s,"target_time":27},"by_weight":{"enabled":%s,"target_weight":38,"auto_tare":false},
        "pre_infusion":{"enabled":%s,"time":3,"pause":4})";
    for (int mask = 0; mask < 16; ++mask) {
        const bool automatic = mask & 1, time = mask & 2, weight = mask & 4, infusion = mask & 8;
        char brew[400];
        std::snprintf(brew, sizeof brew, values, time ? "true" : "false", weight ? "true" : "false", infusion ? "true" : "false");
        const Bean b = import(legacyFile(std::string(R"(,"brew":{"mode":)") + (automatic ? "1," : "0,") + brew + "}")).config.machine.beans[0];
        CHECK(near(b.targetS, automatic && time ? 27 : 0));
        CHECK(near(b.targetG, automatic && weight ? 38 : 0));
        CHECK(near(b.preinfuseS, infusion ? 3 : 0) && near(b.pauseS, infusion ? 4 : 0));
    }

    const auto scale = [](const char* sensors) {
        std::string text = legacyFile(R"(,"brew":{"by_weight":{"auto_tare":false}},"display":{"blescale_brew_timer":false})");
        const std::string at = R"("temperature":{"type":0})";
        text.insert(text.find(at) + at.size(), sensors);
        return import(text);
    };
    const ScaleConfig off = scale(R"(,"scale":{"enabled":false,"type":0})").config.machine.scale;
    CHECK(off.enabled && off.autoTare && off.timer);
    const ScaleConfig ble = scale(R"(,"scale":{"enabled":true,"type":2})").config.machine.scale;
    CHECK(ble.enabled && !ble.autoTare && !ble.timer);
    const LegacyImport wired = scale(R"(,"scale":{"enabled":true,"type":0})");
    CHECK(!wired.config.machine.scale.enabled && hasNote(wired, "HX711"));
}

void testImportSystem() {
    const LegacyImport i = import(legacyFile(R"(,"system":{"hostname":"kaffee-1","auth":{"enabled":true,"username":"max","password":"admin"}},"mqtt":{"enabled":true})"));
    CHECK(std::string(i.config.hostname) == "kaffee-1");
    CHECK(i.config.auth.enabled && std::string(i.config.auth.username) == "max" && i.authPassword == "admin");
    CHECK(hasNote(i, "MQTT") && hasNote(i, "Standardpasswort"));
    const LegacyImport bad = import(legacyFile(R"(,"system":{"hostname":"Meine Silvia","auth":{"enabled":true,"username":"","password":"x"}})"));
    CHECK(std::string(bad.config.hostname) == "silvia" && !bad.config.auth.enabled);
}

// --- Einstellungen ---

bool patch(AppConfig& c, const std::string& text, std::string* error = nullptr) {
    std::string reason;
    const std::string before = storedJson(c);
    const bool ok = applyPatch(text.data(), text.size(), c, reason);
    CHECK(ok == reason.empty());
    if (!ok) CHECK(storedJson(c) == before);   // alles oder nichts
    if (error) *error = reason;
    Settings copy = c.machine;
    CHECK(!sanitize(copy));
    return ok;
}

void testSettings() {
    AppConfig c;
    CHECK(patch(c, "{}"));
    CHECK(patch(c, R"({"steamTemp":125,"readyBand":0.8,"pid":{"kp":7.5},"scale":{"lag":1.5,"drip":2.4},"lamp":1})"));
    CHECK(near(c.machine.readyBandK, 0.8f) && !patch(c, R"({"readyBand":3})"));
    CHECK(near(c.machine.steamTempC, 125) && near(c.machine.pid.kp, 7.5f) && near(c.machine.pid.ti, Settings{}.pid.ti));
    CHECK(c.machine.overheat && settingsJson(c).find("\"overheat\":true") != std::string::npos);
    CHECK(patch(c, R"({"overheat":false})") && !c.machine.overheat && !patch(c, R"({"overheat":1})"));
    {
        AppConfig stored;
        const std::string text = storedJson(c);
        CHECK(parseStored(text.data(), text.size(), stored) && !stored.machine.overheat);
        CHECK(parseStored("{}", 2, stored) && stored.machine.overheat);   // Stand vor dieser Einstellung
    }
    CHECK(patch(c, R"({"overheat":true})"));
    CHECK(patch(c, R"({"warmupBoost":5,"groupTau":6})"));   // aus alten Sicherungen, ohne Wirkung
    CHECK(near(c.machine.scale.lagS, 1.5f) && c.machine.scale.autoTare && c.machine.lamp == LampMode::Once);

    std::string error;
    CHECK(!patch(c, R"({"brewBoost":50,"steamTemp":500})", &error));
    CHECK(error.find("„steamTemp“") == 0);
    CHECK(!patch(c, R"({"pid":{"kp":1e9}})", &error) && error.find("„pid.kp“") == 0);
    CHECK(!patch(c, R"({"hw":{"brew":{"toggle":1}}})", &error) && error.find("„hw.brew.toggle“") == 0);
    CHECK(!patch(c, R"({"beans":[{"name":"A"},{"name":"B","temp":50}]})", &error) && error.find("„beans[1].temp“") == 0);
    for (const char* bad : {"", "[]", "null", "{", "{}x", R"({"steamTemp":NaN})", R"({"steamTemp":1e999})", R"({"steamTemp":"120"})",
                            R"({"steamTemp":null})", R"({"unknown":1})", R"({"beans":[]})", R"({"beans":{}})", R"({"beans":[1]})",
                            R"({"beans":[{"name":""}]})", R"({"activeBean":1})", R"({"activeBean":-1})",
                            R"({"activeBean":0.5})", R"({"lamp":3})", R"({"powerOn":-1})", R"({"backflush":{"cycles":300}})",
                            R"({"hostname":"-x"})", R"({"hostname":"A"})", R"({"hostname":""})", R"({"hw":{"sensor":2}})",
                            R"({"hw":{"confirmed":1}})", R"({"standbyEnabled":1})", R"({"pid":5})", R"({"auth":{"enabled":false}})"}) {
        if (patch(c, bad)) {
            ++s_failed;
            std::printf("angenommen, sollte abgelehnt werden: %s\n", bad);
        }
    }
    CHECK(!patch(c, R"({"beans":[{"name":"0123456789012345678901234567890123"}]})"));
    CHECK(patch(c, R"({"grinder":{"step":0.25,"finerIsLower":false},"beans":[{"name":"A","targetWeight":38,"dose":19,"grind":12.25,"effectiveGoal":99}]})"));
    CHECK(near(c.machine.grinder.step, 0.25f) && !c.machine.grinder.finerIsLower && near(c.machine.beans[0].grind, 12.25f));
    CHECK(near(c.machine.beans[0].doseG, 19) && c.machine.beans[0].goalS == 0 && settingsJson(c).find("\"effectiveGoal\":28") != std::string::npos);
    CHECK(patch(c, R"({"grinder":{"since":70000}})") && c.machine.grinder.since == 70000 && !patch(c, R"({"grinder":{"since":-1}})"));
    CHECK(!patch(c, R"({"grinder":{"step":0}})") && !patch(c, R"({"beans":[{"name":"A","goal":200}]})"));
    std::string deep(3000, '[');
    CHECK(!patch(c, deep));
    CHECK(!patch(c, "{\"beans\":" + deep + "}"));

    // Weniger Bohnen als zuvor, in einem Aufruf und mit gemeinsam gesetzter aktiver Bohne.
    CHECK(patch(c, R"({"beans":[{"name":"A"},{"name":"B","species":2,"roast":2,"temp":91,"preinfuse":3,"pause":4,"target":28,"targetWeight":36},{"name":"C"}],"activeBean":2})"));
    CHECK(c.machine.activeBean == 2 && c.machine.beanCount == 3 && near(c.machine.beans[1].targetG, 36));
    CHECK(patch(c, R"({"beans":[{"name":"Kenia \"AA\""}]})"));
    CHECK(c.machine.activeBean == 0 && c.machine.beanCount == 1);

    // Nur lesbare Felder werden ignoriert; die Antwort laesst sich unveraendert zurueckschicken.
    CHECK(patch(c, R"({"scale":{"name":"X","address":"Y"}})") && c.machine.scale.name[0] == '\0');
    const std::string shown = settingsJson(c);
    CHECK(patch(c, shown));
    CHECK(settingsJson(c) == shown);
    CHECK(shown.find(R"("limits":{"brewTemp":[80,105],"steamTemp":[110,135]})") != std::string::npos);
    CHECK(shown.find("hash") == std::string::npos && shown.find("auth") == std::string::npos);

    CHECK(patch(c, R"({"hw":{"sensor":1}})") && near(c.machine.steamTempC, 120));
    CHECK(!patch(c, R"({"steamTemp":125})"));
}

void testStored() {
    AppConfig c;
    CHECK(patch(c, R"({"hw":{"confirmed":true,"heaterActiveHigh":false},"beans":[{"name":"Äthiopien ☕\n"},{"name":"B"}],"activeBean":1,"powerOn":2,
        "plant":{"valid":true,"gain":0.00456789,"delay":7.25,"loss":0.000512,"ambient":21.5},"hostname":"bar"})"));
    std::strcpy(c.machine.scale.address, "aa:bb:cc:dd:ee:ff");
    std::strcpy(c.machine.scale.name, "LUNAR-1");
    c.machine.lastOn = true;
    c.display = DisplayType::Ssd1306;
    c.auth.enabled = true;
    std::strcpy(c.auth.username, "max");
    for (int i = 0; i < 32; ++i) c.auth.hash[i] = static_cast<uint8_t>(i * 9);
    c.auth.salt[3] = 0xAB;

    const std::string text = storedJson(c);
    AppConfig back;
    CHECK(parseStored(text.data(), text.size(), back));
    CHECK(storedJson(back) == text);
    CHECK(back.machine.lastOn && back.auth.enabled && back.auth.hash[31] == static_cast<uint8_t>(31 * 9) && back.auth.salt[3] == 0xAB);
    CHECK(std::string(back.machine.scale.address) == "aa:bb:cc:dd:ee:ff" && back.display == DisplayType::Ssd1306);
    CHECK(!back.machine.hw.heaterActiveHigh && back.machine.hw.confirmed);

    for (size_t cut = 0; cut < text.size(); ++cut) {
        AppConfig untouched;
        CHECK(!parseStored(text.data(), cut, untouched));
    }
    // Fremde und unsinnige Felder stoeren nicht, die uebrigen gelten.
    const std::string odd = R"({"steamTemp":"x","pid":{"kp":1e99,"ti":40},"future":1,"beans":[{"name":"Z","temp":300}],"activeBean":7})";
    AppConfig o;
    CHECK(parseStored(odd.data(), odd.size(), o));
    CHECK(near(o.machine.steamTempC, 120) && near(o.machine.pid.ti, 40) && near(o.machine.beans[0].tempC, 105) && o.machine.activeBean == 0);
    CHECK(!o.machine.hw.confirmed);
}

void testHardwareChange() {
    AppConfig c;
    const HardwareConfig before = c.machine.hw;
    CHECK(patch(c, R"({"hw":{"confirmed":false,"sensor":0,"brew":{"toggle":true}},"steamTemp":125})"));
    CHECK(sameHardware(before, c.machine.hw));
    for (const char* change : {R"("confirmed":true)", R"("sensor":1)", R"("heaterActiveHigh":false)", R"("pumpActiveHigh":false)",
                               R"("valveActiveHigh":false)", R"("brew":{"enabled":false})", R"("steam":{"toggle":false})",
                               R"("power":{"normallyClosed":true})"}) {
        AppConfig changed;
        CHECK(patch(changed, std::string(R"({"hw":{)") + change + "}}"));
        CHECK(!sameHardware(before, changed.machine.hw));
    }
    const std::string text = restartingJson(c);
    cJSON* root = parseJson(text.data(), text.size());
    CHECK(root && cJSON_IsTrue(cJSON_GetObjectItem(root, "restarting")) && cJSON_GetObjectItem(root, "limits"));
    cJSON_Delete(root);
    CHECK(settingsJson(c).find("restarting") == std::string::npos);
}

void testOwnHost() {
    for (const char* good : {"192.168.1.20", "192.168.4.1:80", "silvia", "SILVIA:80", "silvia.", "silvia.local", "Silvia.Local.:80",
                             "silvia.fritz.box", "silvia.lan", "silvia.home", "silvia.home.arpa", "silvia.internal", "silvia.localdomain"}) {
        CHECK(ownHost(good, "silvia"));
    }
    for (const char* bad : {"", ":80", ".", "silvia.attacker.com", "silvia.attacker.com:80", "silvia.com", "silvia.local.attacker.com",
                            "silvia.fritz.box.attacker.com", "evil.com", "silvia2", "silvi", "xsilvia.local", "silvia..", "local", "a.silvia.local"}) {
        CHECK(!ownHost(bad, "silvia"));
    }
}

void testStateJson() {
    LiveState live;
    live.status.state = State::Ready;
    live.status.tempC = std::numeric_limits<float>::quiet_NaN();
    live.status.rawC = std::numeric_limits<float>::quiet_NaN();
    live.revision = 0xFFFFFFFFu;
    live.storageOk = false;
    live.bean = "A\"\\\x01";
    const std::string text = stateJson(live);
    cJSON* root = parseJson(text.data(), text.size());
    CHECK(root);
    CHECK(cJSON_IsNull(cJSON_GetObjectItem(root, "temp")));
    CHECK(cJSON_IsNull(cJSON_GetObjectItem(root, "raw")));
    CHECK(std::string(cJSON_GetObjectItem(root, "bean")->valuestring) == live.bean);
    CHECK(cJSON_GetObjectItem(root, "rev")->valuedouble == 4294967295.0);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(root, "storageOk")));
    int fields = 0;
    for (const char* key : {"state", "fault", "phase", "temp", "raw", "set", "brewSet", "group", "power", "p", "i", "d", "ff", "on", "ready", "eta",
                            "shot", "scale", "weight", "shotWeight", "flow", "standby", "tuneCycle", "tuneCycles", "tuneError", "backflushCycle",
                            "bean", "shotSeq", "rev", "storageOk"}) {
        CHECK(cJSON_GetObjectItemCaseSensitive(root, key));
        ++fields;
    }
    CHECK(cJSON_GetArraySize(root) == fields);
    cJSON_Delete(root);

    Settings s;
    s.beanCount = 2;
    std::strcpy(s.beans[1].name, "B");
    s.beans[0].targetG = 36;
    Shot shot;
    std::strcpy(shot.bean, s.beans[0].name);
    shot.extractS = 18;
    shot.grams = 36;
    shot.doseG = 18;
    JsonWriter w;
    w.beginObject();
    writeAdvice(w, s, &shot, 1);
    w.endObject();
    CHECK(w.str() == R"({"advice":[{"hint":"finer","seconds":18.0,"grind":0,"shots":1},{"hint":"none","seconds":0.0,"grind":0,"shots":0}]})");
    CHECK(std::string(faultName(Fault::HeaterStuck)) == "heaterstuck" && std::string(faultName(Fault::HeatTimeout)) == "heattimeout");
}

// --- Sensoren ---

std::vector<uint16_t> zacwire(int raw, float bitUs = 125) {
    std::vector<uint16_t> low;
    for (const int byte : {raw >> 8, raw & 0xFF}) {
        low.push_back(static_cast<uint16_t>(bitUs * 0.5f));
        int ones = 0;
        for (int bit = 7; bit >= 0; --bit) {
            const bool one = byte >> bit & 1;
            ones += one;
            low.push_back(static_cast<uint16_t>(bitUs * (one ? 0.25f : 0.75f)));
        }
        low.push_back(static_cast<uint16_t>(bitUs * (ones % 2 ? 0.25f : 0.75f)));
    }
    return low;
}

void testTsic() {
    for (int raw = 0; raw < 2048; ++raw) {
        for (const float bit : {100.0f, 125.0f, 150.0f}) {
            const auto low = zacwire(raw, bit);
            const auto value = decodeTsic306(low.data(), low.size());
            CHECK(value && near(*value, static_cast<float>(raw) * 200 / 2047 - 50));
        }
    }
    CHECK(near(*decodeTsic306(zacwire(0x000).data(), 20), -50) && near(*decodeTsic306(zacwire(0x7FF).data(), 20), 150));
    // Jeder einzelne Bitfehler faellt durch Startbit, Fuellbits oder Paritaet auf.
    const auto good = zacwire(1463);
    for (size_t i = 0; i < good.size(); ++i) {
        auto bad = good;
        bad[i] = bad[i] < 60 ? 94 : 31;
        CHECK(!decodeTsic306(bad.data(), bad.size()));
        for (const uint16_t length : {uint16_t{0}, uint16_t{3}, uint16_t{400}}) {
            bad[i] = length;
            CHECK(!decodeTsic306(bad.data(), bad.size()));
        }
    }
    CHECK(!decodeTsic306(good.data(), 19) && !decodeTsic306(good.data(), 10) && !decodeTsic306(good.data(), 0));
    auto padding = zacwire(1463 | 0x3000);
    CHECK(!decodeTsic306(padding.data(), padding.size()));
}

void testDs18b20() {
    // Beispiel aus dem Datenblatt: 0x0550 = 85,0; 0x0191 = 25,0625; 0xFF5E = -10,125.
    const auto pad = [](int raw, uint8_t high = kDsMarkHigh, uint8_t low = kDsMarkLow) {
        std::vector<uint8_t> p{static_cast<uint8_t>(raw), static_cast<uint8_t>(raw >> 8), high, low, 0x7F, 0xFF, 0x0C, 0x10, 0};
        p[8] = crc8Maxim(p.data(), 8);
        return p;
    };
    CHECK(near(*decodeDs18b20(pad(0x0550).data()), 85) && near(*decodeDs18b20(pad(0x0191).data()), 25.0625f));
    CHECK(near(*decodeDs18b20(pad(0xFF5E).data()), -10.125f));
    // Einschaltwert mit den EEPROM-Werten ab Werk (CRC 1C) und mit anderem EEPROM-Inhalt: kein Messwert.
    const uint8_t powerOn[] = {0x50, 0x05, 0x4B, 0x46, 0x7F, 0xFF, 0x0C, 0x10, 0x1C};
    CHECK(crc8Maxim(powerOn, 8) == 0x1C && !decodeDs18b20(powerOn));
    CHECK(!decodeDs18b20(pad(0x0550, 0, 0).data()) && !decodeDs18b20(pad(0x0550, kDsMarkHigh, 0x46).data()));
    const uint8_t rom[] = {0x02, 0x1C, 0xB8, 0x01, 0x00, 0x00, 0x00};   // Beispiel aus Maxim AN27
    CHECK(crc8Maxim(rom, 7) == 0xA2);
    auto p = pad(0x05D0);
    for (int bit = 0; bit < 72; ++bit) {
        p[bit / 8] ^= 1 << (bit % 8);
        CHECK(!decodeDs18b20(p.data()));
        p[bit / 8] ^= 1 << (bit % 8);
    }
    const std::vector<uint8_t> zeros(9, 0), ones(9, 0xFF);
    CHECK(!decodeDs18b20(zeros.data()) && !decodeDs18b20(ones.data()));
}

void testFilter() {
    for (const uint32_t start : {0u, 0xFFFFFFFFu - 250u}) {   // auch ueber den Ueberlauf von millis hinweg
        uint32_t t = start;
        SampleFilter f(0, 150, false);
        CHECK(!f.accept(20, t += 100) && !f.accept(20.1f, t += 100) && f.accept(20.2f, t += 100));
        CHECK(f.accept(20.3f, t += 100));
        CHECK(!f.accept(95, t += 100) && f.accept(20.4f, t += 100));                      // Ausreisser
        CHECK(!f.accept(-20, t += 100) && !f.accept(151, t += 100) && !f.accept(NAN, t += 100));
        CHECK(!f.accept(60, t += 100) && !f.accept(60, t += 100) && f.accept(60, t += 100)); // echter Sprung, z. B. Kontakt wieder da
        f.reset();
        CHECK(!f.accept(60, t += 100));
    }
    uint32_t t = 0;
    SampleFilter d(0, 125, true);
    for (int i = 0; i < 10; ++i) CHECK(!d.accept(85, t += 760));
    CHECK(!d.accept(84, t += 760) && !d.accept(84.2f, t += 760) && d.accept(84.5f, t += 760));
    CHECK(d.accept(85, t += 760));                                                        // passt zum Verlauf
    SampleFilter cold(0, 125, true);
    CHECK(!cold.accept(20, 0) && !cold.accept(20, 760) && cold.accept(20, 1520));
    CHECK(!cold.accept(85, 2280) && cold.accept(20, 3040));
}

void testDebouncer() {
    Debouncer d;
    CHECK(d.take());                              // unbekannt gilt als betaetigt
    uint32_t t = 0xFFFFFFF0u;
    const auto run = [&](bool level, int samples) {
        for (int i = 0; i < samples; ++i) d.sample(level, t += 10);
    };
    run(false, 5);
    CHECK(d.known() && !d.take());
    run(true, 2);
    run(false, 5);
    CHECK(!d.take());                             // 20 ms Prellen
    run(true, 5);
    run(false, 5);
    CHECK(d.take() && !d.take());                 // kurzer Tastendruck zwischen zwei Regelschritten
    run(true, 20);
    CHECK(d.take() && d.take());
    run(false, 2);
    CHECK(d.take());
    run(false, 5);
    d.take();
    CHECK(!d.take());
}

} // namespace

int main() {
    testImportHardware();
    testImportControl();
    testImportBrewing();
    testImportSystem();
    testSettings();
    testStored();
    testHardwareChange();
    testOwnHost();
    testStateJson();
    testTsic();
    testDs18b20();
    testFilter();
    testDebouncer();
    std::printf("%d Pruefungen, %d Fehler\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
