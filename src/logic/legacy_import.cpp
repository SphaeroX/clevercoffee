#include "legacy_import.h"

#include "config_json.h"

#include "cJSON.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>

namespace silvia {

namespace {

class LegacyFile {
  public:
    LegacyFile(const char* text, size_t length) : root_(parseJson(text, length)) {}
    ~LegacyFile() { cJSON_Delete(root_); }
    LegacyFile(const LegacyFile&) = delete;
    LegacyFile& operator=(const LegacyFile&) = delete;

    bool valid() const { return cJSON_IsObject(root_); }

    const cJSON* at(std::string_view path) const {
        const cJSON* node = root_;
        while (node && !path.empty()) {
            const size_t dot = path.find('.');
            const std::string key(path.substr(0, dot));
            node = cJSON_GetObjectItemCaseSensitive(node, key.c_str());
            path = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
        }
        return node;
    }

    std::optional<float> number(const char* path) const {
        const cJSON* node = at(path);
        if (!cJSON_IsNumber(node) || !std::isfinite(static_cast<float>(node->valuedouble))) return std::nullopt;
        return static_cast<float>(node->valuedouble);
    }

    /// Nur ganze Zahlen im Bereich 0..max; alles andere gilt als fehlend.
    std::optional<int> choice(const char* path, int max) const {
        const cJSON* node = at(path);
        if (!cJSON_IsNumber(node) || node->valuedouble < 0 || node->valuedouble > max) return std::nullopt;
        if (node->valuedouble != std::floor(node->valuedouble)) return std::nullopt;
        return node->valueint;
    }

    /// Aeltere Versionen schrieben 0/1 statt true/false.
    std::optional<bool> boolean(const char* path) const {
        const cJSON* node = at(path);
        if (cJSON_IsBool(node)) return cJSON_IsTrue(node) != 0;
        if (cJSON_IsNumber(node) && (node->valuedouble == 0 || node->valuedouble == 1)) return node->valuedouble == 1;
        return std::nullopt;
    }
    bool on(const char* path) const { return boolean(path).value_or(false); }

    std::string text(const char* path) const {
        const cJSON* node = at(path);
        return cJSON_IsString(node) ? node->valuestring : "";
    }

  private:
    cJSON* root_;
};

std::string format(const char* pattern, double a, double b) {
    char text[160];
    std::snprintf(text, sizeof text, pattern, a, b);
    return text;
}

void importHardware(const LegacyFile& f, HardwareConfig& hw, std::vector<std::string>& notes) {
    const auto heater = f.choice("hardware.relays.heater.trigger_type", 1);
    const auto pump = f.choice("hardware.relays.pump.trigger_type", 1);
    const auto valve = f.choice("hardware.relays.valve.trigger_type", 1);
    const auto sensor = f.choice("hardware.sensors.temperature.type", 1);
    if (heater) hw.heaterActiveHigh = *heater == 1;
    if (pump) hw.pumpActiveHigh = *pump == 1;
    if (valve) hw.valveActiveHigh = *valve == 1;
    if (sensor) hw.sensor = static_cast<SensorType>(*sensor);

    const auto readSwitch = [&](const std::string& name, SwitchConfig& target) {
        const std::string base = "hardware.switches." + name;
        if (const auto enabled = f.boolean((base + ".enabled").c_str())) target.enabled = *enabled;
        const auto type = f.choice((base + ".type").c_str(), 1);
        const auto mode = f.choice((base + ".mode").c_str(), 1);
        if (type) target.toggle = *type == 1;
        if (mode) target.normallyClosed = *mode == 1;
        return !target.enabled || (type && mode);
    };
    const bool switchesComplete = readSwitch("brew", hw.brew) & readSwitch("steam", hw.steam) & readSwitch("power", hw.power);

    const bool relaysComplete = heater && pump && valve && sensor;
    // Werkseinstellung der alten Firmware ist "kein Bruehschalter". Bei dieser Maschine heisst das: Datei wurde neu angelegt.
    const bool factory = !f.on("hardware.switches.brew.enabled");
    hw.confirmed = relaysComplete && switchesComplete && !factory;
    if (factory) {
        hw.brew.enabled = true;
        hw.steam.enabled = true;
    }
    if (!relaysComplete) {
        notes.emplace_back("In der alten Konfiguration fehlen Angaben zu Relais oder Temperatursensor. Bitte die Hardware in den Einstellungen prüfen und bestätigen, vorher heizt die Maschine nicht.");
    } else if (factory) {
        notes.emplace_back("Die alte Konfiguration sieht nach Werkseinstellungen aus (Brühschalter nicht aktiv). Bitte die Hardware in den Einstellungen prüfen und bestätigen, vorher heizt die Maschine nicht.");
    } else if (!switchesComplete) {
        notes.emplace_back("In der alten Konfiguration sind Schalter unvollständig beschrieben. Bitte die Hardware in den Einstellungen prüfen und bestätigen, vorher heizt die Maschine nicht.");
    }
}

void importControl(const LegacyFile& f, Settings& s, std::vector<std::string>& notes) {
    const auto kp = f.number("pid.regular.kp");
    if (kp) s.pid.kp = *kp / 10.0f;   // alte Stellgroesse: 0..1000 je 1000-ms-Fenster
    s.pid.ti = f.number("pid.regular.tn").value_or(s.pid.ti);
    s.pid.td = f.number("pid.regular.tv").value_or(s.pid.td);
    if (kp) notes.emplace_back(format("PID übernommen: Kp %g entspricht jetzt %g %%/K, Tn und Tv sind unverändert.", *kp, *kp / 10.0f));
    if (f.on("pid.use_ponm")) {
        notes.emplace_back("Die alten PID-Werte galten für die Reglerform „PonM“, die es nicht mehr gibt. Bitte einmal Autotune ausführen.");
    }
    notes.emplace_back("I-Begrenzung, Glättungsfaktor, eigener Brüh- und Dampf-PID sowie die Heizpause beim Bezug entfallen; der neue Regler braucht sie nicht.");

    s.sensorOffsetC = f.number("brew.temp_offset").value_or(0);
    const float steam = f.number("steam.setpoint").value_or(s.steamTempC);
    s.steamTempC = std::fmin(steam, maxSteamTemp(s.hw.sensor));
    if (s.steamTempC != steam) notes.emplace_back(format("Dampftemperatur von %g °C auf %g °C begrenzt.", steam, s.steamTempC));

    if (const auto mode = f.choice("pid.power_on_behaviour", 2)) {
        s.powerOn = static_cast<PowerOn>(*mode);
    } else {
        s.powerOn = PowerOn::Standby;
        notes.emplace_back("Nach dem Einschalten bleibt die Maschine jetzt im Standby. Das lässt sich in den Einstellungen ändern.");
    }
    s.lastOn = f.on("pid.enabled");
    s.standbyEnabled = f.boolean("standby.enabled").value_or(s.standbyEnabled);
    s.standbyMin = f.number("standby.time").value_or(s.standbyMin);
    s.backflushCycles = static_cast<uint8_t>(f.choice("backflush.cycles", 255).value_or(s.backflushCycles));
    s.backflushFillS = f.number("backflush.fill_time").value_or(s.backflushFillS);
    s.backflushFlushS = f.number("backflush.flush_time").value_or(s.backflushFlushS);
}

void importBrewing(const LegacyFile& f, Settings& s, std::vector<std::string>& notes) {
    Bean& bean = s.beans[0];
    bean.tempC = f.number("brew.setpoint").value_or(0);
    const bool automatic = f.number("brew.mode").value_or(0) != 0;
    const bool byTime = automatic && f.on("brew.by_time.enabled");
    const bool byWeight = automatic && f.on("brew.by_weight.enabled");
    if (byTime) bean.targetS = f.number("brew.by_time.target_time").value_or(f.number("brew.target_time").value_or(25));
    if (byWeight) bean.targetG = f.number("brew.by_weight.target_weight").value_or(f.number("brew.target_weight").value_or(36));
    if (byTime && byWeight) notes.emplace_back("Zeit- und Gewichtsziel sind gesetzt: Das Gewicht gewinnt, die Zeit gilt nur ohne Waage.");
    if (f.on("brew.pre_infusion.enabled")) {
        bean.preinfuseS = f.number("brew.pre_infusion.time").value_or(2);
        bean.pauseS = f.number("brew.pre_infusion.pause").value_or(5);
    }
    if (f.at("features.brew_control") && !f.at("brew.by_time.enabled")) {
        notes.emplace_back("Die Konfiguration stammt aus einer frühen Version: Automatischer Stopp ist aus, bitte bei der Bohne neu einstellen.");
    }

    if (f.on("hardware.sensors.scale.enabled")) {
        if (f.number("hardware.sensors.scale.type").value_or(0) == 2) {
            s.scale.autoTare = f.boolean("brew.by_weight.auto_tare").value_or(s.scale.autoTare);
            s.scale.timer = f.boolean("display.blescale_brew_timer").value_or(s.scale.timer);
        } else {
            s.scale.enabled = false;
            notes.emplace_back("Die verkabelte Waage (HX711) wird nicht mehr unterstützt. Für eine Bluetooth-Waage bitte die Waage in den Einstellungen einschalten.");
        }
    }
}

void importSystem(const LegacyFile& f, LegacyImport& out) {
    AppConfig& c = out.config;
    if (f.at("system.hostname")) {
        const std::string name = f.text("system.hostname");
        if (validHostname(name.c_str())) {
            std::snprintf(c.hostname, sizeof c.hostname, "%s", name.c_str());
        } else {
            out.notes.emplace_back("Der alte Netzwerkname enthielt unzulässige Zeichen, die Maschine heißt jetzt „silvia“.");
        }
    }
    c.displayEnabled = f.boolean("hardware.oled.enabled").value_or(true);
    c.display = static_cast<DisplayType>(f.choice("hardware.oled.type", 1).value_or(0));

    if (f.on("system.auth.enabled")) {
        const std::string user = f.text("system.auth.username");
        const std::string password = f.text("system.auth.password");
        if (user.empty() || user.size() >= sizeof c.auth.username || user.find(':') != std::string::npos || password.empty()) {
            out.notes.emplace_back("Der alte Zugangsschutz war unvollständig und ist aus. Bitte Benutzer und Passwort neu setzen.");
        } else {
            c.auth.enabled = true;
            std::snprintf(c.auth.username, sizeof c.auth.username, "%s", user.c_str());
            out.authPassword = password;
            if (password == "admin") out.notes.emplace_back("Das Web-Passwort ist noch das Standardpasswort. Bitte ändern.");
        }
    }

    const struct {
        const char* path;
        const char* note;
    } dropped[] = {
        {"mqtt.enabled", "MQTT und Home Assistant werden nicht mehr unterstützt. Alte Einträge in Home Assistant bitte dort löschen."},
        {"hardware.sensors.pressure.enabled", "Der Drucksensor wird nicht mehr unterstützt."},
        {"hardware.sensors.watertank.enabled", "Der Wassertanksensor wird nicht mehr unterstützt: Bitte selbst auf den Wasserstand achten."},
        {"hardware.leds.status.enabled", "Die Status-LED wird nicht mehr angesteuert."},
        {"hardware.leds.brew.enabled", "Die Brüh-LED wird nicht mehr angesteuert."},
        {"hardware.leds.steam.enabled", "Die Dampf-LED wird nicht mehr angesteuert."},
        {"hardware.switches.hot_water.enabled", "Der Heißwasserschalter-Eingang wird nicht mehr ausgewertet, der Schalter arbeitet in Originalverdrahtung."},
        {"system.offline_mode", "Der Offline-Modus entfällt: Ohne WLAN öffnet die Maschine selbst das Netz „Silvia-Setup“."},
    };
    for (const auto& d : dropped) {
        if (f.on(d.path)) out.notes.emplace_back(d.note);
    }
}

} // namespace

bool importLegacy(const char* text, size_t length, LegacyImport& out) {
    out = LegacyImport{};
    const LegacyFile file(text, length);
    if (!file.valid()) return false;

    Settings& s = out.config.machine;
    importHardware(file, s.hw, out.notes);
    importControl(file, s, out.notes);
    importBrewing(file, s, out.notes);
    importSystem(file, out);

    const Settings wanted = s;
    if (sanitize(s)) {
        if (s.beans[0].tempC != wanted.beans[0].tempC) {
            out.notes.emplace_back(format("Brühtemperatur von %g °C auf %g °C begrenzt.", wanted.beans[0].tempC, s.beans[0].tempC));
        }
        if (s.steamTempC != wanted.steamTempC) {
            out.notes.emplace_back(format("Dampftemperatur von %g °C auf %g °C begrenzt.", wanted.steamTempC, s.steamTempC));
        }
        if (s.pid.kp != wanted.pid.kp || s.pid.ti != wanted.pid.ti || s.pid.td != wanted.pid.td) {
            out.notes.emplace_back("PID-Werte lagen außerhalb der erlaubten Grenzen und wurden begrenzt. Bitte Autotune ausführen.");
        }
    }
    return true;
}

} // namespace silvia
