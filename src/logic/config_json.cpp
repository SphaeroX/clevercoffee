#include "config_json.h"

#include "json_writer.h"

#include "cJSON.h"
#include "core/grind.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <type_traits>

namespace silvia {

namespace {

constexpr int kMaxDepth = 8;

struct JsonDelete {
    void operator()(cJSON* node) const { cJSON_Delete(node); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDelete>;

void writeSwitch(JsonWriter& w, const char* key, const SwitchConfig& s) {
    w.beginObject(key)
        .boolean("enabled", s.enabled)
        .boolean("toggle", s.toggle)
        .boolean("normallyClosed", s.normallyClosed)
        .endObject();
}

std::string hex(const uint8_t* data, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 15];
    }
    return out;
}

bool unhex(const cJSON* node, uint8_t* data, size_t size) {
    if (!cJSON_IsString(node) || std::strlen(node->valuestring) != size * 2) return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (size_t i = 0; i < size; ++i) {
        const int hi = digit(node->valuestring[2 * i]);
        const int lo = digit(node->valuestring[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        data[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return true;
}

/// Grenzen stehen nur in sanitize(); hier werden sie dort abgefragt.
float limitOf(float Settings::*field, float probe) {
    Settings s;
    s.*field = probe;
    sanitize(s);
    return s.*field;
}

float beanLimit(float probe) {
    Settings s;
    s.beans[0].tempC = probe;
    sanitize(s);
    return s.beans[0].tempC;
}

std::string write(const AppConfig& c, bool stored) {
    const Settings& s = c.machine;
    JsonWriter w;
    w.beginObject();
    w.beginObject("hw")
        .boolean("confirmed", s.hw.confirmed)
        .integer("sensor", static_cast<int>(s.hw.sensor))
        .boolean("heaterActiveHigh", s.hw.heaterActiveHigh)
        .boolean("pumpActiveHigh", s.hw.pumpActiveHigh)
        .boolean("valveActiveHigh", s.hw.valveActiveHigh);
    writeSwitch(w, "brew", s.hw.brew);
    writeSwitch(w, "steam", s.hw.steam);
    writeSwitch(w, "power", s.hw.power);
    w.endObject();

    w.beginArray("beans");
    for (int i = 0; i < s.beanCount && i < kMaxBeans; ++i) {
        const Bean& b = s.beans[i];
        w.beginObject()
            .string("name", b.name)
            .integer("species", static_cast<int>(b.species))
            .integer("roast", static_cast<int>(b.roast))
            .number("temp", b.tempC);
        if (!stored) w.number("effectiveTemp", beanTemp(b));
        w.number("preinfuse", b.preinfuseS)
            .number("pause", b.pauseS)
            .number("target", b.targetS)
            .number("targetWeight", b.targetG)
            .number("dose", b.doseG)
            .number("goal", b.goalS);
        if (!stored) w.number("effectiveGoal", goalTime(b));
        w.number("grind", b.grind)
            .endObject();
    }
    w.endArray();
    w.integer("activeBean", s.activeBean);

    w.beginObject("pid").number("kp", s.pid.kp).number("ti", s.pid.ti).number("td", s.pid.td).endObject();
    w.beginObject("plant")
        .boolean("valid", s.plant.valid)
        .number("gain", s.plant.gain)
        .number("delay", s.plant.delay)
        .number("loss", s.plant.loss)
        .number("ambient", s.plant.ambient)
        .endObject();
    w.number("sensorOffset", s.sensorOffsetC)
        .number("steamTemp", s.steamTempC)
        .number("brewBoost", s.brewBoostPct)
        .number("coast", s.coastS)
        .boolean("overheat", s.overheat)
        .number("readyBand", s.readyBandK)
        .integer("lamp", static_cast<int>(s.lamp))
        .integer("powerOn", static_cast<int>(s.powerOn))
        .boolean("standbyEnabled", s.standbyEnabled)
        .number("standbyMin", s.standbyMin);
    w.beginObject("scale")
        .boolean("enabled", s.scale.enabled)
        .boolean("autoTare", s.scale.autoTare)
        .boolean("timer", s.scale.timer)
        .number("lag", s.scale.lagS)
        .boolean("learnLag", s.scale.learnLag)
        .string("name", s.scale.name)
        .string("address", s.scale.address)
        .endObject();
    w.beginObject("grinder")
        .number("step", s.grinder.step)
        .boolean("finerIsLower", s.grinder.finerIsLower)
        .number("slope", s.grinder.slope)
        .number("trust", s.grinder.trust)
        .integer("since", static_cast<int>(s.grinder.since));
    // Nur zur Anzeige: so viel langsamer wird ein Bezug mit einem Schritt feiner.
    if (!stored) w.number("effect", std::exp(grindSlope(s.grinder) * s.grinder.step) - 1);
    w.endObject();
    w.beginObject("backflush")
        .integer("cycles", s.backflushCycles)
        .number("fill", s.backflushFillS)
        .number("flush", s.backflushFlushS)
        .endObject();
    w.string("hostname", c.hostname);

    if (stored) {
        // lastOn zaehlt nur beim Wiederherstellen; sonst wuerde jedes Ein- und Ausschalten den Flash beschreiben.
        w.boolean("lastOn", s.powerOn == PowerOn::Restore && s.lastOn);
        w.beginObject("display")
            .boolean("enabled", c.displayEnabled)
            .integer("type", static_cast<int>(c.display))
            .endObject();
        w.beginObject("auth")
            .boolean("enabled", c.auth.enabled)
            .string("username", c.auth.username)
            .string("salt", hex(c.auth.salt, sizeof c.auth.salt))
            .string("hash", hex(c.auth.hash, sizeof c.auth.hash))
            .endObject();
    } else {
        w.beginObject("limits");
        w.beginArray("brewTemp").number(nullptr, beanLimit(1)).number(nullptr, beanLimit(1000)).endArray();
        w.beginArray("steamTemp")
            .number(nullptr, limitOf(&Settings::steamTempC, 1))
            .number(nullptr, maxSteamTemp(s.hw.sensor))
            .endArray();
        w.endObject();
    }
    w.endObject();
    return w.take();
}

/// Uebertraegt JSON-Felder in AppConfig. Streng (API) bricht beim ersten Fehler ab,
/// nachsichtig (Speicher) ueberspringt unlesbare Felder.
class Reader {
  public:
    Reader(AppConfig& config, bool strict) : c_(config), s_(config.machine), strict_(strict) {}

    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }

    void read(const cJSON* root) {
        // "warmupBoost" und "groupTau" stehen noch in alten Sicherungen und werden ueberlesen.
        if (!object(root, "",
                    {"hw", "beans", "activeBean", "pid", "plant", "sensorOffset", "steamTemp", "brewBoost", "warmupBoost",
                     "groupTau", "coast", "overheat", "readyBand", "lamp", "powerOn", "standbyEnabled", "standbyMin", "scale", "grinder", "backflush",
                     "hostname", "limits"})) {
            return;
        }
        if (const cJSON* hw = child(root, "hw")) readHardware(hw);
        if (const cJSON* beans = child(root, "beans")) readBeans(beans);
        integer(root, "activeBean", s_.activeBean, 0, s_.beanCount - 1);
        if (const cJSON* pid = child(root, "pid"); pid && object(pid, "pid", {"kp", "ti", "td"})) {
            number(pid, "kp", s_.pid.kp);
            number(pid, "ti", s_.pid.ti);
            number(pid, "td", s_.pid.td);
        }
        if (const cJSON* plant = child(root, "plant");
            plant && object(plant, "plant", {"valid", "gain", "delay", "loss", "ambient"})) {
            boolean(plant, "valid", s_.plant.valid);
            number(plant, "gain", s_.plant.gain);
            number(plant, "delay", s_.plant.delay);
            number(plant, "loss", s_.plant.loss);
            number(plant, "ambient", s_.plant.ambient);
        }
        number(root, "sensorOffset", s_.sensorOffsetC);
        number(root, "steamTemp", s_.steamTempC);
        if (s_.steamTempC > maxSteamTemp(s_.hw.sensor)) {
            if (child(root, "steamTemp")) fail(root, "steamTemp", "liegt über dem Messbereich des Sensors");
            s_.steamTempC = maxSteamTemp(s_.hw.sensor);
        }
        number(root, "brewBoost", s_.brewBoostPct);
        number(root, "coast", s_.coastS);
        boolean(root, "overheat", s_.overheat);
        number(root, "readyBand", s_.readyBandK);
        enumeration(root, "lamp", s_.lamp, 2);
        enumeration(root, "powerOn", s_.powerOn, 2);
        boolean(root, "standbyEnabled", s_.standbyEnabled);
        number(root, "standbyMin", s_.standbyMin);
        if (const cJSON* scale = child(root, "scale");
            scale && object(scale, "scale", {"enabled", "autoTare", "timer", "lag", "learnLag", "drip", "name", "address"})) {
            boolean(scale, "enabled", s_.scale.enabled);
            boolean(scale, "autoTare", s_.scale.autoTare);
            boolean(scale, "timer", s_.scale.timer);
            // "drip" (Nachlauf in Gramm) steht noch in alten Sicherungen und wird ueberlesen.
            number(scale, "lag", s_.scale.lagS);
            boolean(scale, "learnLag", s_.scale.learnLag);
            if (!strict_) {
                text(scale, "name", s_.scale.name, sizeof s_.scale.name);
                text(scale, "address", s_.scale.address, sizeof s_.scale.address);
            }
        }
        if (const cJSON* grinder = child(root, "grinder");
            grinder && object(grinder, "grinder", {"step", "finerIsLower", "slope", "trust", "since", "effect"})) {
            number(grinder, "step", s_.grinder.step);
            boolean(grinder, "finerIsLower", s_.grinder.finerIsLower);
            number(grinder, "slope", s_.grinder.slope);
            number(grinder, "trust", s_.grinder.trust);
            integer(grinder, "since", s_.grinder.since, 0, 1000000000);
        }
        if (const cJSON* flush = child(root, "backflush"); flush && object(flush, "backflush", {"cycles", "fill", "flush"})) {
            integer(flush, "cycles", s_.backflushCycles, 1, 255);
            number(flush, "fill", s_.backflushFillS);
            number(flush, "flush", s_.backflushFlushS);
        }
        if (child(root, "hostname")) {
            char name[sizeof c_.hostname] = "";
            text(root, "hostname", name, sizeof name);
            if (validHostname(name)) {
                std::memcpy(c_.hostname, name, sizeof name);
            } else {
                fail(root, "hostname", "darf nur a-z, 0-9 und Bindestriche enthalten (höchstens 32 Zeichen)");
            }
        }
    }

    void readPrivate(const cJSON* root) {
        boolean(root, "lastOn", s_.lastOn);
        if (const cJSON* display = child(root, "display")) {
            boolean(display, "enabled", c_.displayEnabled);
            enumeration(display, "type", c_.display, 1);
        }
        if (const cJSON* auth = child(root, "auth")) {
            Auth a;
            boolean(auth, "enabled", a.enabled);
            text(auth, "username", a.username, sizeof a.username);
            if (unhex(child(auth, "salt"), a.salt, sizeof a.salt) && unhex(child(auth, "hash"), a.hash, sizeof a.hash)) c_.auth = a;
        }
    }

  private:
    static const cJSON* child(const cJSON* node, const char* key) { return cJSON_GetObjectItemCaseSensitive(node, key); }

    void fail(const cJSON* node, const char* key, const char* reason) {
        if (strict_ && error_.empty()) error_ = "„" + (node == scopeNode_ ? scope_ : std::string()) + key + "“ " + reason;
    }

    bool object(const cJSON* node, const char* name, std::initializer_list<const char*> known) {
        if (!cJSON_IsObject(node)) {
            if (strict_ && error_.empty()) error_ = *name ? "„" + std::string(name) + "“ muss ein Objekt sein" : "JSON-Objekt erwartet";
            return false;
        }
        scopeNode_ = node;
        scope_ = *name ? std::string(name) + "." : "";
        for (const cJSON* item = node->child; strict_ && item; item = item->next) {
            const bool found = std::any_of(known.begin(), known.end(), [&](const char* k) { return std::strcmp(k, item->string) == 0; });
            if (!found) fail(node, item->string, "ist unbekannt");
        }
        return true;
    }

    /// Prueft einen gerade gesetzten Wert gegen sanitize().
    void checkRange(const cJSON* node, const char* key) {
        if (strict_ && error_.empty() && sanitize(s_)) fail(node, key, "liegt außerhalb der erlaubten Grenzen");
    }

    void boolean(const cJSON* node, const char* key, bool& target) {
        const cJSON* item = child(node, key);
        if (!item) return;
        if (cJSON_IsBool(item)) target = cJSON_IsTrue(item);
        else fail(node, key, "muss true oder false sein");
    }

    void number(const cJSON* node, const char* key, float& target) {
        const cJSON* item = child(node, key);
        if (!item) return;
        if (!cJSON_IsNumber(item) || !std::isfinite(static_cast<float>(item->valuedouble))) return fail(node, key, "muss eine Zahl sein");
        target = static_cast<float>(item->valuedouble);
        checkRange(node, key);
    }

    bool whole(const cJSON* node, const char* key, const cJSON* item, int min, int max, int& value) {
        if (!cJSON_IsNumber(item) || item->valuedouble != std::floor(item->valuedouble)) {
            fail(node, key, "muss eine ganze Zahl sein");
            return false;
        }
        if (item->valuedouble < min || item->valuedouble > max) {
            fail(node, key, "liegt außerhalb der erlaubten Grenzen");
            return false;
        }
        value = item->valueint;
        return true;
    }

    template <typename Int>
    void integer(const cJSON* node, const char* key, Int& target, int min, int max) {
        int value = 0;
        const cJSON* item = child(node, key);
        if (item && whole(node, key, item, min, max, value)) {
            target = static_cast<Int>(value);
            checkRange(node, key);
        }
    }

    template <typename Enum>
    void enumeration(const cJSON* node, const char* key, Enum& target, int max) {
        int value = 0;
        const cJSON* item = child(node, key);
        if (item && whole(node, key, item, 0, max, value)) target = static_cast<Enum>(value);
    }

    void text(const cJSON* node, const char* key, char* target, size_t size) {
        const cJSON* item = child(node, key);
        if (!item) return;
        if (!cJSON_IsString(item)) return fail(node, key, "muss ein Text sein");
        const size_t length = std::strlen(item->valuestring);
        if (length >= size) return fail(node, key, "ist zu lang");
        std::memset(target, 0, size);
        std::memcpy(target, item->valuestring, length);
    }

    void readSwitch(const cJSON* hw, const char* key, SwitchConfig& target) {
        const cJSON* node = child(hw, key);
        const std::string name = std::string("hw.") + key;
        if (!node || !object(node, name.c_str(), {"enabled", "toggle", "normallyClosed"})) return;
        boolean(node, "enabled", target.enabled);
        boolean(node, "toggle", target.toggle);
        boolean(node, "normallyClosed", target.normallyClosed);
    }

    void readHardware(const cJSON* hw) {
        if (!object(hw, "hw", {"confirmed", "sensor", "heaterActiveHigh", "pumpActiveHigh", "valveActiveHigh", "brew", "steam", "power"})) return;
        HardwareConfig& h = s_.hw;
        boolean(hw, "confirmed", h.confirmed);
        enumeration(hw, "sensor", h.sensor, 1);
        boolean(hw, "heaterActiveHigh", h.heaterActiveHigh);
        boolean(hw, "pumpActiveHigh", h.pumpActiveHigh);
        boolean(hw, "valveActiveHigh", h.valveActiveHigh);
        readSwitch(hw, "brew", h.brew);
        readSwitch(hw, "steam", h.steam);
        readSwitch(hw, "power", h.power);
    }

    void readBeans(const cJSON* beans) {
        const int count = cJSON_IsArray(beans) ? cJSON_GetArraySize(beans) : 0;
        if (count < 1 || count > kMaxBeans) return fail(nullptr, "beans", "muss 1 bis 8 Bohnen enthalten");
        for (int i = 0; i < kMaxBeans; ++i) s_.beans[i] = Bean{};
        s_.beanCount = static_cast<uint8_t>(count);
        if (s_.activeBean >= count) s_.activeBean = 0;
        int i = 0;
        for (const cJSON* node = beans->child; node; node = node->next, ++i) {
            const std::string name = "beans[" + std::to_string(i) + "]";
            if (!object(node, name.c_str(),
                        {"name", "species", "roast", "temp", "effectiveTemp", "preinfuse", "pause", "target", "targetWeight",
                         "dose", "goal", "effectiveGoal", "grind"})) {
                continue;
            }
            Bean& b = s_.beans[i];
            text(node, "name", b.name, sizeof b.name);
            if (b.name[0] == '\0') fail(node, "name", "darf nicht leer sein");
            enumeration(node, "species", b.species, 2);
            enumeration(node, "roast", b.roast, 2);
            number(node, "temp", b.tempC);
            number(node, "preinfuse", b.preinfuseS);
            number(node, "pause", b.pauseS);
            number(node, "target", b.targetS);
            number(node, "targetWeight", b.targetG);
            number(node, "dose", b.doseG);
            number(node, "goal", b.goalS);
            number(node, "grind", b.grind);
        }
    }

    AppConfig& c_;
    Settings& s_;
    bool strict_;
    const cJSON* scopeNode_ = nullptr;
    std::string scope_;
    std::string error_;
};

} // namespace

bool validHostname(const char* name) {
    const size_t length = std::strlen(name);
    if (length < 1 || length > 32 || name[0] == '-' || name[length - 1] == '-') return false;
    return std::all_of(name, name + length, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

float maxSteamTemp(SensorType sensor) {
    const float machine = limitOf(&Settings::steamTempC, 1000);
    return sensor == SensorType::Ds18b20 ? std::min(machine, 120.0f) : machine;
}

std::string settingsJson(const AppConfig& config) {
    return write(config, false);
}

std::string restartingJson(const AppConfig& config) {
    std::string text = settingsJson(config);
    text.pop_back();
    return text + R"(,"restarting":true})";
}

std::string storedJson(const AppConfig& config) {
    return write(config, true);
}

bool sameHardware(const HardwareConfig& a, const HardwareConfig& b) {
    // Bytevergleich, damit auch kuenftige Felder zaehlen; nur ohne Fuellbytes zulaessig.
    static_assert(std::has_unique_object_representations_v<HardwareConfig>);
    return std::memcmp(&a, &b, sizeof a) == 0;
}

cJSON* parseJson(const char* text, size_t length) {
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '{' || c == '[') {
            if (++depth > kMaxDepth) return nullptr;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    const char* end = nullptr;
    cJSON* root = cJSON_ParseWithLengthOpts(text, length, &end, false);
    for (; root && end && end < text + length; ++end) {
        if (*end != ' ' && *end != '\t' && *end != '\r' && *end != '\n' && *end != '\0') {
            cJSON_Delete(root);
            return nullptr;
        }
    }
    return root;
}

bool parseStored(const char* text, size_t length, AppConfig& config) {
    const JsonPtr root(parseJson(text, length));
    if (!cJSON_IsObject(root.get())) return false;
    AppConfig next;
    Reader reader(next, false);
    reader.read(root.get());
    reader.readPrivate(root.get());
    sanitize(next.machine);
    config = next;
    return true;
}

bool applyPatch(const char* text, size_t length, AppConfig& config, std::string& error) {
    const JsonPtr root(parseJson(text, length));
    if (!root) {
        error = "Ungültiges JSON";
        return false;
    }
    AppConfig next = config;
    Reader reader(next, true);
    reader.read(root.get());
    if (!reader.ok()) {
        error = reader.error();
        return false;
    }
    config = next;
    return true;
}

} // namespace silvia
